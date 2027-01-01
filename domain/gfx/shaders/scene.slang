// The GPU-resident scene, mirrored once for every shader that reads it (docs/plan/04-renderer.md
// §4.2). No bindings and no entry points: the cull pass, the three rasterizers, the resolve, and
// the cluster acceleration structure records all include this file, so the structs the CPU pins
// with size tables are written down here exactly once instead of in each shader. A shader that
// includes it names it in the `DEPENDS` of its `engine_shaders()`, the way brdf.slang is named.
//
// A scene is instances of meshes. Every mesh lives in one set of global buffers with the offsets
// baked into each ClusterDesc; a MeshDesc says which clusters a mesh owns and which 16-bit
// position grid it is on, and an InstanceDesc places one mesh in the world. The unit of work is
// the **pair** (instance, cluster): instance i owns its mesh's clusters starting at
// `first_pair`, a prefix sum over the instances in order. The visible list holds one
// `uint2 {instance, cluster}` per surviving pair, and the visibility buffer's id is
// `pair << 8 | triangle` — the scene's pair, not the list entry, so that a depth tie goes to the
// same surface whatever order the frame drew in (`pair_of`, and docs/subsystems/gfx.md, "The tie
// rule").

#ifndef ENGINE_SCENE_SLANG
#define ENGINE_SCENE_SLANG

// Mirrors geometry::ClusterDesc (48 bytes).
struct ClusterDesc {
  uint vertex_offset;
  uint triangle_offset;
  uint vertex_count;
  uint triangle_count;
  float3 center;
  float radius;
  float3 cone_apex;  // normal cone for backface culling (cull pass only)
  uint cone;         // axis snorm8 x, y, z in bytes 0..2, cutoff snorm8 in byte 3
};

// Mirrors geometry::VertexAttributes (8 bytes).
struct VertexAttributes {
  uint normal_oct;
  uint uv_half2;
};

// Mirrors geometry::VertexExtra (12 bytes): what an imported asset says about a vertex beyond its
// normal and first UV (roadmap G2) — the author's tangent (`geometry::encode_tangent`; zero is "no
// tangent"), a second UV set in two halves, and an RGBA8 colour. Scene-wide and parallel to the
// attributes when any mesh of the scene carries one, and absent (address 0) otherwise. Read as words
// (`vertex_extra_word`), since a 12-byte stride is not one every pointer layout agrees on.
static const uint k_vertex_extra_words = 3u;
uint vertex_extra_word(uint64_t extra, uint vertex, uint word) {
  return ((uint*)extra)[vertex * k_vertex_extra_words + word];
}

// Mirrors gfx::MeshDesc (64 bytes): one per mesh of the scene. The last four addresses are
// where a deformed instance's positions come from instead of the grid.
struct MeshDesc {
  float4 quant;        // xyz grid origin, w grid step: this mesh's own grid
  uint64_t quantized;  // uint16_t[3 * vertex_count] of the whole scene, padded to an even count
  uint first_cluster;  // this mesh's range of the global cluster array
  uint cluster_count;
  uint64_t deform_pool;   // float[3 * pool_vertices]: the frame's deformed-vertex pool, or 0
  uint64_t deform_slots;  // uint[] per visible entry: its pool vertex base, or k_no_pool_slot
  uint64_t templates;     // uint64_t[]: a cluster template address per global cluster index, or 0
  uint64_t skin;          // SkinBinding[]: eight bytes per scene-wide vertex, or 0
};

// Mirrors gfx::InstanceDesc (96 bytes): one per instance, in order of first_pair. Where it is, is a
// WorldCell — `cell` on the world's 64 m grid and the offset into it, which is the 3x4's
// translation column — and a frame never reads it but through `instance_point` (below), which
// measures it from the frame's eye (ADR-0053, gfx.md "The instance's layout").
struct InstanceDesc {
  float4 rows[3];  // mesh space to the cell's frame: (linear row r, local[r])
  int3 cell;
  uint mesh;
  uint material_base;  // added to the cluster's material index in the resolve
  uint first_pair;
  float scale_max;  // largest axis scale: radii and LOD errors multiply by it
  uint flags;       // bit 0: uniform scale; bit 1: a terrain tile's UVs from its corner
  uint deform;      // entry of the DeformDesc table; k_invalid_deform: rigid
  // Mesh-space slack the cull pass adds to every sphere of this instance, so a deformed instance
  // whose vertices leave their rest positions is still culled conservatively. Zero for a rigid
  // one, and a float plus zero is exact, so the rigid arithmetic is unchanged.
  float bounds_padding;
  uint terrain;  // 1 + this instance's terrain level in the frame's TerrainLevelDesc table, or 0
  uint band;     // the hand-off band (below), or with no role the instance's tint (R261); 0 none
};
// InstanceDesc::flags bit 1 (gfx::k_instance_uv_from_corner; bit 0, k_instance_uniform_scale, is
// below with the cull's constants): a terrain tile whose UVs are measured from its corner, which
// the material's lookup puts back in the scene grid's frame (`terrain_uv_offset`).
static const uint k_instance_uv_from_corner = 2u;

// ---- the frame's origin (ADR-0053; docs/subsystems/gfx.md, "The frame's origin") ----------------
//
// **No shader holds or computes an absolute world position.** A frame has one origin, its eye, and
// every position a pass works with is measured from it. What a pass is given of the eye is this:
// its cell, its offset into the cell, and what that offset's rounding to a float left over.

// Mirrors gfx::FrameEye (48 bytes): engine::WorldEye in three 16-byte rows. All zero is the world's
// origin, and an instance is then where it is stored, to the bit.
struct FrameEye {
  int3 cell;
  uint masks;  // flags: k_eye_mask_tables, k_eye_software_count (gfx::FrameEye::masks)
  float3 local;
  float pad1;
  float3 residual;
  float pad2;
};

// FrameEye::masks' bits (gfx::k_eye_mask_tables, gfx::k_eye_software_count).
static const uint k_eye_mask_tables = 1u;     // the scene's MaskTables right after it (below)
static const uint k_eye_software_count = 2u;  // a view's CullParams eye: its `sw_args` reachable
// Where a CullParams eye sits in its block, and the software run's count block (T165).
static const uint64_t k_cull_params_eye_offset = 480;      // gfx::k_cull_params_eye_offset
static const uint64_t k_cull_params_sw_args_offset = 200;  // gfx::k_cull_params_sw_args_offset

// The software run's survivor count a rasterizer's eye leads to, or ~0 when it leads to none
// (T165: the software rasterizer's folded dispatch rejects its last row's overhang against it).
uint software_count(uint64_t eye_address, FrameEye eye) {
  if (eye_address == 0 || (eye.masks & k_eye_software_count) == 0) return 0xffffffffu;
  const uint64_t block = eye_address - k_cull_params_eye_offset;
  return *(uint*)(*(uint64_t*)(block + k_cull_params_sw_args_offset));
}

// **engine::relative_axis (core/math/world.h), operation for operation**: where a stored position
// is from the frame's eye along one axis. The cells' difference times the pitch, which is exact (to
// 2^24 cells), then the two offsets, in the order that keeps every intermediate the size of the
// result — `(cells - eye) + local` where the point's cell is above the eye's, which near the eye is
// an eye at the top of its cell and a point at the bottom of the next, and `(cells + local) - eye`
// otherwise — and the eye's residual last. `precise` asks that nothing fuse or reorder it, and
// today's compiler passes the word on to no driver (gfx.md, "Exact arithmetic"). The world-eye test
// holds this function to the CPU's to the bit, and a scene moved by whole cells hands it the same
// operands and gets the same bits.
float relative_axis(int cell, float local, int eye_cell, float eye_local, float eye_residual) {
  precise const float cells = float(cell - eye_cell) * 64.0;
  precise const float from_local =
      cells > 0.0 ? (cells - eye_local) + local : (cells + local) - eye_local;
  precise const float result = from_local - eye_residual;
  return result;
}

// The instance's translation from the frame's eye: engine::relative(WorldCell, WorldEye).
float3 instance_from_eye(InstanceDesc instance, FrameEye eye) {
  return float3(
      relative_axis(instance.cell.x, instance.rows[0].w, eye.cell.x, eye.local.x, eye.residual.x),
      relative_axis(instance.cell.y, instance.rows[1].w, eye.cell.y, eye.local.y, eye.residual.y),
      relative_axis(instance.cell.z, instance.rows[2].w, eye.cell.z, eye.local.z, eye.residual.z));
}

// **A point measured from the frame's eye, measured from the corner of the eye's cell instead**
// (R276): the origin a reflection's far field is kept in (renderer's reflect_far.h, which mirrors
// this as `reflect_far_ray_origin`), so that its top level stands while the eye crosses the cell.
// The offset is the eye's own place in its cell, under 64 m an axis, and never a world position.
// The offset first and the residual last: the two added to each other would round the residual
// away. A direction and every distance along the ray are what they were. The order is written
// and not enforced (gfx.md, "Exact arithmetic"): a driver that adds the two first loses the
// residual, at most half a float step of an offset under 64 m, two micrometres.
float3 far_field_origin(float3 from_eye, FrameEye eye) {
  return (from_eye + eye.local) + eye.residual;
}

// Mirrors gfx::CullNodeDesc (32 bytes; R188 stage 1, renderer.md "Nodes before instances"): up to
// 64 consecutive instance slots of one block of the layout, with a sphere round every live
// instance's tested sphere in the frame of its anchor's cell (`node_from_eye`, below).
struct CullNodeDesc {
  float4 sphere;    // xyz the centre in the anchor cell's frame, w the radius; w < 0: nothing live
  uint first_slot;
  uint span;        // slots | live << 8 | the largest cascade policy << 16 (0: every cascade)
  uint terrain;     // the live instances' one terrain level, or k_cull_node_mixed_terrain
  uint anchor;      // the slot whose cell the sphere is measured from
};
static const uint k_cull_node_slots = 64u;              // gfx::k_cull_node_slots
static const uint k_cull_node_mixed_terrain = 0xffffffffu;  // gfx::k_cull_node_mixed_terrain

// A mesh-space direction through the instance's linear part.
float3 instance_direction(InstanceDesc instance, float3 v) {
  return float3(dot(instance.rows[0].xyz, v), dot(instance.rows[1].xyz, v),
                dot(instance.rows[2].xyz, v));
}

// **Every reader moves a mesh-space point into the frame through this**: the linear part, then the
// instance's translation from the eye (`from_eye`, which a reader computes once per instance and
// hands every vertex). The point's distance from the eye is what the sum rounds at, so a vertex by
// the eye is as fine as a float is there, wherever in the world the eye is.
float3 instance_point(InstanceDesc instance, float3 from_eye, float3 p) {
  return instance_direction(instance, p) + from_eye;
}

// A point of the instance in its **cell's** frame — the 3x4 alone, the cell's corner at the origin.
// What a test against something stored in the same frame takes (the scene grid's hole: the grid is
// at cell zero, so its cell's frame is its mesh space).
float3 instance_cell_point(InstanceDesc instance, float3 p) {
  return float3(dot(instance.rows[0], float4(p, 1.0)), dot(instance.rows[1], float4(p, 1.0)),
                dot(instance.rows[2], float4(p, 1.0)));
}

// The visibility buffer's extent as gfx::draw_extent packs it.
uint extent_width(uint extent) { return extent & 0xffffu; }
uint extent_height(uint extent) { return extent >> 16; }

// The frame's eye a block names: a FrameEye* or 0, which is the world's origin.
FrameEye load_eye(uint64_t address) {
  if (address == 0) {
    FrameEye origin;
    origin.cell = int3(0, 0, 0);
    origin.masks = 0;
    origin.local = float3(0.0, 0.0, 0.0);
    origin.pad1 = 0.0;
    origin.residual = float3(0.0, 0.0, 0.0);
    origin.pad2 = 0.0;
    return origin;
  }
  return ((FrameEye*)address)[0];
}

// Mirrors gfx::TerrainField (24 bytes): one evaluated height field on a window of a terrain
// level's lattice, sample (i, j) at lattice point (i0 + i, j0 + j), rows of x in order of z.
struct TerrainField {
  uint64_t heights;  // float[nx * nz], metres
  int i0;
  int j0;
  uint nx;
  uint nz;
};

// Mirrors gfx::TerrainLevelDesc (96 bytes): a terrain level as this frame draws it — its lattice,
// the two fields it blends, the padding its spheres take, and the square the next finer level
// draws instead (deform.slang's terrain stage; cluster_cull.slang drops a cluster wholly inside
// `hole`). Two kinds (gfx::TerrainLevelDesc): the scene's grid (`spacing_mm` 0), in its mesh
// space, which is the world, with `origin`, `spacing` and `hole` in metres; and a world-lattice
// level (`spacing_mm` > 0), whose tiles are instances at their corners and whose vertices the pool
// pass writes relative to them (`terrain_corner_mm`).
struct TerrainLevelDesc {
  TerrainField a;
  TerrainField b;
  float2 origin;  // x, z of lattice point (0, 0): the scene's grid's
  float spacing;
  float blend;    // 0 draws a, 1 draws b
  float padding;  // replaces InstanceDesc::bounds_padding for the level's clusters
  float skirt;    // a skirt vertex (its rest normal points down) hangs this far under the field
  // k_terrain_level_named: a vertex whose rest normal points below y = -0.5 is drawn from the level it
  // names (a world tile's border along a coarser tile; gfx::TerrainLevelDesc::flags).
  uint flags;
  int spacing_mm;  // a world-lattice level's millimetres between points; 0 for the scene's grid
  float4 hole;     // x0, z0, x1, z1, the scene's grid's; none when x1 <= x0
};
static const uint k_terrain_level_named = 1u;

// **A terrain tile's corner in whole millimetres from the world's origin** (gfx::terrain_corner_mm,
// operation for operation): a world-lattice level's tile is an instance at its corner, whose cell
// and local (`gfx::set_terrain_corner`) are whole millimetres; the local times 1000 in float32 is
// within a hundredth of a millimetre of them, so rounding gives them back exactly.
int64_t terrain_corner_axis_mm(int cell, float local) {
  return int64_t(cell) * 64000 + int64_t(round(local * 1000.0));
}

// **Where a tile's corner stands in the scene grid's UV frame** (gfx::terrain_uv_offset, operation
// for operation; gfx::k_instance_uv_from_corner): a world tile's UVs are measured from its corner,
// so the material's lookup adds this to the interpolated UV — the corner less the frame's corner,
// in millimetres, times the frame's UV units per millimetre. Float32 and not the integers
// `terrain_corner_axis_mm` uses, because every shaded pixel of the ground runs it and 64-bit
// integer arithmetic is emulated: each term is a whole number of millimetres, so the sum is exact
// while the corner is within 16.7 km of the frame's — over any grid a float32 map is baked for —
// and past that the UV is beyond 1, where the maps clamp. Zero for any other instance.
float2 terrain_uv_offset(InstanceDesc instance, int x0_mm, int z0_mm, float per_mm) {
  if ((instance.flags & k_instance_uv_from_corner) == 0) return float2(0.0, 0.0);
  precise const float x = (float(instance.cell.x) * 64000.0 - float(x0_mm)) +
                          round(instance.rows[0].w * 1000.0);
  precise const float z = (float(instance.cell.z) * 64000.0 - float(z0_mm)) +
                          round(instance.rows[2].w * 1000.0);
  precise const float2 offset = float2(x, z) * per_mm;
  return offset;
}

// a / b rounded down, for b > 0 (SPIR-V's integer division truncates towards zero).
int64_t terrain_floor_div(int64_t a, int64_t b) {
  const int64_t q = a / b;
  return a - q * b < 0 ? q - 1 : q;
}

// The lattice index along one axis of a point `rest_m` metres from a tile's corner at `corner_mm`,
// on the world's lattice at `spacing_mm`: the corner's whole spacings in integers, and what is left
// of it plus the rest position in float32, which is the size of a tile and not of the world.
int terrain_lattice_index(int64_t corner_mm, float rest_m, int64_t spacing_mm) {
  const int64_t q = terrain_floor_div(corner_mm, spacing_mm);
  const float r = float(corner_mm - q * spacing_mm);
  return int(q + int64_t(round((r + rest_m * 1000.0) / float(spacing_mm))));
}

// Lattice point `index` at `spacing_mm`, in metres from a tile's corner at `corner_mm`: exact in
// millimetres, rounded to float32 once at the size of the tile.
float terrain_from_corner(int index, int64_t spacing_mm, int64_t corner_mm) {
  return float(int64_t(index) * spacing_mm - corner_mm) / 1000.0;
}

// Mirrors gfx::DeformDesc (48 bytes): one per deformed instance, read by the pool pass alone.
// `stages` is a **mask** of the chain's stages plus the procedural kind, not an exclusive mode.
// `joints` and `weights` are per instance and `MeshDesc::skin` is per mesh, which is the split a
// crowd needs: one binding stream, one array of bone matrices and one of weights per character.
// Where in the pool the instance writes is **not** here — the pool is suballocated per frame per
// visible entry, so that address is `MeshDesc::deform_slots[entry]`.
struct DeformDesc {
  uint stages;         // k_deform_stage_* | the procedural kind in k_deform_kind_mask
  uint joint_count;    // the bone-matrix array's length; 0 leaves a skinned instance at rest
  uint first_channel;  // this mesh's first entry of the scene's morph channel array
  uint channel_count;  // the width of `weights`' two halves
  uint first_vertex;   // this mesh's first scene-wide vertex: what indexes `cache`
  uint first_part;     // a flora instance's first FloraPartPose of the frame's table (deform.slang)
  uint64_t joints;    // JointMatrix[joint_count], or 0
  uint64_t weights;   // float[2 * channel_count]: static weights then pose weights
  uint64_t cache;     // float3 per mesh vertex: the static stage's kept result, or 0
};

// Mirrors geometry::MorphChannel (16 bytes).
struct MorphChannel {
  float position_scale;
  float normal_scale;    // 0: this channel carries no normal deltas
  float max_displacement;
  float default_weight;
};

// Mirrors geometry::MorphSlice (12 bytes): one channel's run of deltas inside one cluster.
struct MorphSlice {
  uint channel;
  uint first_delta;
  uint delta_count;
};

// Mirrors gfx::DeformCacheVertex (16 bytes): what the static shape stage keeps between frames,
// one per vertex of the instance's mesh. The normal is in it because a cache of positions alone
// would leave the stage's morph scan running every frame for the normals, which is the cost the
// cache exists to remove.
struct DeformCacheVertex {
  float3 position;
  uint normal;  // octahedral, geometry::encode_normal_oct's packing
};

// Mirrors geometry::SkinBinding (8 bytes): four u8 joint indices then four u8 weights summing to
// 255. Read as two 32-bit words, because a byte array through a device address would be four
// loads where the hardware wants one.
struct SkinBinding {
  uint packed_joints;
  uint packed_weights;
};

// Mirrors anim::JointMatrix (48 bytes): the affine 3x4 of model * inverse_bind, three float4
// rows, so skinning a position is three dot products with float4(p, 1) and the fourth row that
// is always (0, 0, 0, 1) is never stored or loaded.
struct JointMatrix {
  float4 rows[3];
};

// ---- alpha-tested materials (docs/subsystems/renderer.md, "Alpha-tested geometry") -------------
//
// Mirrors gfx::MaskTables (32 bytes): the scene's material table, a material index per cluster and
// the vertex attributes, which is what it takes to tell a masked pair from an opaque one and to
// test its mask. The cull pass has them in its block; a rasterizer reaches them through the eye it
// is given (`ClusterDrawParams::eye` points at `CullParams::eye`, and the tables follow it there),
// and only when that eye's `masks` word says they are there — a standalone eye, or a frame with no
// masked material, reads as no tables at all.
struct MaskTables {
  uint64_t materials;          // ResolveMaterial[] (material.slang)
  uint64_t cluster_materials;  // uint per cluster
  uint64_t attributes;         // VertexAttributes[] parallel to the vertices
  uint64_t fade;               // uint2 per pair: the cross-fade's splits and seed (alpha_mask.slang)
};

struct MaskedEye {
  FrameEye eye;
  MaskTables masks;
};

// ResolveMaterial's size and its `flags` word's offset (gfx::ResolveMaterial, pinned by gfx's size
// table), so that the cull pass and the plain rasterizers can read one word of a material without
// declaring the bindless arrays material.slang brings.
static const uint k_resolve_material_bytes = 128;  // 112 until R234's `specular`
static const uint k_resolve_material_flags_offset = 44;
// gfx::k_material_alpha_mask, a common flag: this test asks no class, so no class's bit may be 32
// (water.slang's `material_flag_classes_are_apart` refuses one; R141).
static const uint k_material_masked = 32u;

MaskTables no_mask_tables() {
  MaskTables t;
  t.materials = 0;
  t.cluster_materials = 0;
  t.attributes = 0;
  t.fade = 0;
  return t;
}

// The tables a rasterizer's eye carries, or none.
MaskTables load_mask_tables(uint64_t eye_address, FrameEye eye) {
  if (eye_address == 0 || (eye.masks & k_eye_mask_tables) == 0) return no_mask_tables();
  return ((MaskedEye*)eye_address)->masks;
}

// The table index of the material pair (instance, cluster) shades with.
uint pair_material(MaskTables tables, InstanceDesc instance, uint cluster) {
  uint* cluster_materials = (uint*)tables.cluster_materials;
  return cluster_materials[cluster] + instance.material_base;
}

bool material_is_masked(MaskTables tables, uint material) {
  uint* flags = (uint*)(tables.materials + uint64_t(material) * k_resolve_material_bytes +
                        k_resolve_material_flags_offset);
  return (*flags & k_material_masked) != 0;
}

// True when the pair's material is alpha-tested; false whenever the frame carries no tables.
bool pair_masked(MaskTables tables, InstanceDesc instance, uint cluster) {
  if (tables.materials == 0) return false;
  return material_is_masked(tables, pair_material(tables, instance, cluster));
}

// The cross-fade's seed for an instance (the fade table's second word, which `fade_keeps` in
// alpha_mask.slang hashes with the pixel), from its placement alone — the bits of its offset into
// its cell and of its rotation and scale — and never from its index, which is its place in the
// scene's layout and so the order the instances reached the renderer: a seed from the index made
// the screen door of every masked pair inside a band follow that order (R170, 2026-11-16;
// renderer.md, "The cross-fade"). Not the cell itself, so a scene moved by whole cells draws the
// same bytes (gfx.md, "The frame's origin"). A whole read and a streamed one place an instance at
// the same bits, so they hash alike; both sides of a transition are one instance, so their pixels
// stay complementary.
//
// lowbias32 (Chris Wellons, hash-prospector, The Unlicense): the credit is at `hex_hash` in
// domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
uint fade_mix(uint h) {  // lowbias32
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}
uint fade_seed(InstanceDesc instance) {
  uint h = fade_mix(asuint(instance.rows[0].w) ^ 0x9e3779b9u);
  h = fade_mix(h ^ asuint(instance.rows[1].w));
  h = fade_mix(h ^ asuint(instance.rows[2].w));
  h = fade_mix(h ^ asuint(instance.rows[0].x));
  return fade_mix(h ^ asuint(instance.rows[0].z));
}

// A vertex's UV, off the rest attribute stream (a deformed vertex keeps its UV).
float2 vertex_uv(MaskTables tables, uint vertex) {
  VertexAttributes* attributes = (VertexAttributes*)tables.attributes;
  const uint packed = attributes[vertex].uv_half2;
  return float2(f16tof32(packed & 0xffffu), f16tof32(packed >> 16));
}
// ---- geometry streaming (docs/plan/04-renderer.md §4.3 step 3 and §4.9) -----------------------
//
// A scene's clusters are laid out in fixed-size **pages**, and a viewer may hold only some of
// them. Three tables travel with the scene and stay resident whatever the budget, because the
// cull pass tests every pair of every frame and has to be able to say "not that one" about a
// cluster whose payload is not here: the page table itself, the page each cluster is in, and the
// clusters each cluster refines into. They are 12 bytes a cluster plus 48 bytes a page against
// the ~1.5 KB a cluster the page holds, which is the ratio that makes the split worth making.

// Mirrors geometry::ClusterPageDesc (48 bytes). The cull pass reads none of it today — the
// drawing rule needs only `page_of_cluster` and the residency word — but the record is the
// streaming contract the way ClusterDesc is the geometry one, so it is written down here once,
// beside the tables that index it, rather than in whichever pass first needs `level_min`.
struct ClusterPageDesc {
  uint first_cluster;
  uint cluster_count;
  uint first_vertex;
  uint vertex_count;
  uint first_triangle;
  uint triangle_count;
  uint level_min;
  uint level_max;
  uint first_child_page;
  uint child_page_count;
  uint bytes;
  uint flags;
};

static const uint k_page_root = 1u;      // nothing coarser can replace it: pinned, never evicted
static const uint k_page_oversized = 2u;  // one group did not fit in a page of its own

// Mirrors geometry::ClusterChildren (two uint): the run of clusters one cluster refines into,
// which is the group it was simplified from and which the page builder keeps contiguous. A
// level-0 cluster is original geometry and has `cluster_count` zero.
struct ClusterChildren {
  uint first_cluster;
  uint cluster_count;
};

// Mirrors geometry::PageRequest (12 bytes): what one missing page is worth to the cluster that
// could not refine into it. The CPU heap reads these words without a conversion.
struct PageRequest {
  uint page;
  float screen_px;  // the projected diameter of the requesting cluster's sphere, in pixels
  float distance;   // observer to the near side of that sphere
};

static const uint k_instance_uniform_scale = 1u;
// gfx::k_instance_cascade_* / k_instance_shadow_rest / k_instance_untraced: the caster policy of
// the instance's species (R95). Bits 2-4: 0 every cascade, n + 1 the n nearest alone; bit 5: the
// cascades draw it at rest; bit 6: never met by a light's ray (R110; drawn by a traced picture).
static const uint k_instance_cascade_shift = 2u;
static const uint k_instance_cascade_mask = 7u << 2;
static const uint k_instance_shadow_rest = 1u << 5;
static const uint k_instance_untraced = 1u << 6;
// gfx::k_ray_mask_* / instance_ray_mask (cluster_cull.h; gfx.md, "The ray mask"): bit 0 of a
// top-level instance's mask is the caster bit, which every light query traces with alone; the
// camera's rays trace with every bit but the caster bit (`k_ray_mask_camera`, R140), which meets
// every drawn record and no caster's own record (the caster bit alone). An untraced instance has
// every bit but the caster bit.
static const uint k_ray_mask_caster = 1u;
static const uint k_ray_mask_all = 0xffu;
static const uint k_ray_mask_drawn_only = 0xfeu;
static const uint k_ray_mask_camera = 0xfau;  // gfx::k_ray_mask_camera: not bit 0, nor 2 (G268)
uint instance_ray_mask(uint flags) {
  return (flags & k_instance_untraced) != 0 ? k_ray_mask_drawn_only : k_ray_mask_all;
}
// **Whether a field-kind instance is a caster near the eye** (G249 candidate d; gfx::
// near_field_caster, operation for operation): the caster policy's untraced-at-rest pair, its
// origin (`instance_from_eye`) nearer the eye than `radius_m`; never with a radius of 0. One
// function for its three readers — the top-level mask, G269's caster cut and the canopy's law
// (G304), which takes the drawn blades' leaf area off exactly where the first two make them cast —
// so none can disagree.
bool near_field_caster(InstanceDesc instance, float radius_m, float3 from_eye) {
  const uint field = k_instance_untraced | k_instance_shadow_rest;
  return radius_m > 0.0 && (instance.flags & field) == field &&
         dot(from_eye, from_eye) < radius_m * radius_m;
}
// ---- the hand-off by distance (gfx::k_instance_handoff_*, cluster_cull.h; G136) -----------------
// Flags bits 8-9: 1 the near form of a patch placed twice, 2 its far form; `band` [from, to) the
// distances, centimetres, over which they hand over; bits 10-31 the load-in stamp, the frame count
// modulo 2^22 when the instance's tile came, 0 for one present from the first fill.
static const uint k_instance_handoff_shift = 8u;
static const uint k_instance_handoff_mask = 3u << 8;
static const uint k_instance_handoff_near = 1u << 8;
static const uint k_instance_handoff_far = 2u << 8;
static const uint k_instance_stamp_shift = 10u;
static const uint k_instance_stamp_mask = 0x3fffffu;
static const uint k_handoff_ramp_frames = 30u;
// `band` (gfx::k_band_*, G272): `to` centimetres in bits 16-31, the width in 2 cm steps in bits 0-9,
// bit 10 the painted edge (G278), and in bits 11-15 the density share's thinning code, which keeps
// (31 - code) / 31 of the parts at any distance.
static const uint k_band_width_mask = 0x3ffu;
static const uint k_band_edge = 1u << 10;
static const uint k_band_thin_shift = 11u;
static const uint k_band_thin_mask = 31u << 11;
// The bits an instance with **no hand-off role** holds its tint in (gfx::k_band_tint_mask, R261):
// red's code in 16-23, green's in 24-31, blue's in 0-7; 0 for none, and for one with a role, whose
// bits are its distances. material.slang's `tinted_material_of` turns the code into the factor.
static const uint k_band_tint_mask = 0xffff00ffu;
uint instance_tint_code(InstanceDesc instance) {
  return (instance.flags & k_instance_handoff_mask) != 0u ? 0u : instance.band & k_band_tint_mask;
}
float handoff_from(InstanceDesc instance) {
  return float((instance.band >> 16) - 2u * (instance.band & k_band_width_mask)) * 0.01;
}
float handoff_to(InstanceDesc instance) { return float(instance.band >> 16) * 0.01; }
bool handoff_thinned(InstanceDesc instance) {
  return (instance.band & (k_band_thin_mask | k_band_edge)) != 0u;  // G278: an edge is thinned
}
// gfx::handoff_density, operation for operation: exactly 1 with no thinning.
float handoff_density(InstanceDesc instance) {
  const uint code = (instance.band & k_band_thin_mask) >> k_band_thin_shift;
  return code == 0u ? 1.0 : float(31u - code) * (1.0 / 31.0);
}
// gfx::handoff_density_at, operation for operation (G278): the share at a part's root `at` (x, z of
// the patch's own frame), evenly, or where the edge bit says the edge's code (scene_gen::edge_share:
// bit 4 the amplitude, bit 3 the diagonal, bits 0-2 the line's place) across its 1 m square.
float handoff_density_at(InstanceDesc instance, float2 at) {
  if ((instance.band & k_band_edge) == 0u) return handoff_density(instance);
  const uint code = (instance.band & k_band_thin_mask) >> k_band_thin_shift;
  const bool diagonal = (code & 8u) != 0u;
  const float amplitude = (code & 16u) != 0u ? 1.0 : 0.6666667;
  const float along = diagonal ? (at.x + at.y) * 0.70710678 : at.x;
  const float reach = diagonal ? 0.70710678 : 0.5;
  const float line = reach * (float(2u * (code & 7u)) - 7.0) * 0.125;
  const float keep = 0.5 + (along - line) * (1.0 / 0.5);
  return amplitude * saturate(keep);
}
// gfx::paint_pool_share, operation for operation (G308 stage 2; cluster_cull.h, "the paint
// block"): the share the scene's paint pool (`pool`, a field record's `weights`; 0: none) lays for
// instance `index` at `at` (x, z of the patch's own frame), bilinear between its texels' centres and
// clamped to them, or `otherwise` (the band's share) where the pool names no block for it.
static const uint k_paint_block_header_words = 2u;  // gfx::k_paint_block_header_words
float paint_texel(uint* texels, uint t) {
  return float((texels[t >> 2] >> ((t & 3u) * 8u)) & 0xffu);
}
float paint_pool_share(uint64_t pool, uint index, float2 at, float otherwise) {
  if (pool == 0) return otherwise;
  uint* words = (uint*)pool;
  if (index >= words[0]) return otherwise;
  const uint at_block = words[1u + index];
  if (at_block == 0u) return otherwise;
  const uint side = words[at_block];
  const float half_m = asfloat(words[at_block + 1u]);
  uint* texels = (uint*)(pool + uint64_t(at_block + k_paint_block_header_words) * 4u);
  const float per = float(side) / (2.0 * half_m);
  const float last = float(side - 1u);
  const float tx = clamp((at.x + half_m) * per - 0.5, 0.0, last);
  const float tz = clamp((at.y + half_m) * per - 0.5, 0.0, last);
  const uint ix = min(uint(tx), side - 2u);
  const uint iz = min(uint(tz), side - 2u);
  const float fx = tx - float(ix);
  const float fz = tz - float(iz);
  const uint t = iz * side + ix;
  const float s00 = paint_texel(texels, t);
  const float s10 = paint_texel(texels, t + 1u);
  const float s01 = paint_texel(texels, t + side);
  const float s11 = paint_texel(texels, t + side + 1u);
  return ((s00 * (1.0 - fx) + s10 * fx) * (1.0 - fz) + (s01 * (1.0 - fx) + s11 * fx) * fz) *
         (1.0 / 255.0);
}
// Frames since the instance's stamp at the clock `tick`; a stamp of 0 is settled.
uint handoff_age(InstanceDesc instance, uint tick) {
  const uint stamp = (instance.flags >> k_instance_stamp_shift) & k_instance_stamp_mask;
  return stamp == 0u ? k_handoff_ramp_frames : ((tick - stamp) & k_instance_stamp_mask);
}
// The share of its parts an instance keeps at `d` metres from the view's eye, `age` frames after
// its stamp, times its density share (G272) at its root `at` (G278): gfx::handoff_keep, operation
// for operation. The share alone for an instance with no role.
// `handoff_keep_share` is the same with the density share already read (G308: a paint block's at
// the root, `paint_pool_share`, in place of the band's).
float handoff_keep_share(InstanceDesc instance, float d, uint age, float density) {
  const uint role = instance.flags & k_instance_handoff_mask;
  const float from = handoff_from(instance);
  const float to = handoff_to(instance);
  const float width = to - from;
  const float grown =
      age >= k_handoff_ramp_frames ? 1.0 : float(age) / float(k_handoff_ramp_frames);
  if (role == k_instance_handoff_near) {
    const float share = width > 0.0 ? saturate((to - d) / width) : (d < to ? 1.0 : 0.0);
    return share * grown * density;
  }
  if (role == k_instance_handoff_far) {
    const float share = width > 0.0 ? saturate((d - from) / width) : (d >= from ? 1.0 : 0.0);
    return max(share, 1.0 - grown) * density;
  }
  return density;
}
float handoff_keep(InstanceDesc instance, float d, uint age, float2 at) {
  return handoff_keep_share(instance, d, age, handoff_density_at(instance, at));
}
// The cull pass's test: true when a sphere `distance` metres from the view's eye (its centre) with
// `radius` holds nothing the instance draws — a near form's sphere wholly at or past `to`, a
// settled far form's wholly short of `from` — so the pool pass would collapse every part of it.
bool handoff_outside(InstanceDesc instance, float distance, float radius, uint tick) {
  const uint role = instance.flags & k_instance_handoff_mask;
  if (role == k_instance_handoff_near) return distance - radius >= handoff_to(instance);
  if (role == k_instance_handoff_far) {
    return distance + radius < handoff_from(instance) &&
           handoff_age(instance, tick) >= k_handoff_ramp_frames;
  }
  return false;
}
static const uint k_invalid_deform = 0xffffffffu;
// gfx::k_no_pool_slot: this visible entry has no block in the frame's pool, so every reader takes
// its rest pose. That is the *only* overflow behaviour there is — never garbage, never a crash.
static const uint k_no_pool_slot = 0xffffffffu;
static const uint k_deform_identity = 0u;
static const uint k_deform_wave = 1u;
static const uint k_deform_lattice = 2u;
static const uint k_deform_kind_mask = 3u;
// The chain's stages (gfx::k_deform_stage_*), run in this order and never in another.
static const uint k_deform_stage_static = 0x100u;
static const uint k_deform_stage_pose = 0x200u;
static const uint k_deform_stage_skin = 0x400u;
static const uint k_deform_stage_procedural = 0x800u;
static const uint k_deform_stage_rebuild_cache = 0x1000u;
static const uint k_deform_stage_terrain = 0x2000u;
static const uint k_deform_stage_flora = 0x4000u;
// gfx::k_deform_flora_field: with the flora stage, a mesh's shared record posed as a field (R95).
static const uint k_deform_flora_field = 0x8000u;
// gfx::k_deform_stage_water: a water body's surface at the frame's clock (S100; water_waves.slang).
static const uint k_deform_stage_water = 0x10000u;

// The rest pose: three u16 at 3 * vertex of the mesh's grid, read as the 32-bit words that
// contain them. The stream is padded to an even u16 count on the CPU, so the last word read is
// always inside the buffer. `vertex` is the scene-wide vertex index (vertex_offset + local).
float3 load_quantized_position(MeshDesc mesh, uint vertex) {
  uint* words = (uint*)mesh.quantized;
  const uint i = vertex * 3;
  const uint w0 = words[i >> 1];
  const uint w1 = words[(i + 1) >> 1];
  const uint w2 = words[(i + 2) >> 1];
  const uint x = (i & 1) != 0 ? (w0 >> 16) : (w0 & 0xffff);
  const uint y = ((i + 1) & 1) != 0 ? (w1 >> 16) : (w1 & 0xffff);
  const uint z = ((i + 2) & 1) != 0 ? (w2 >> 16) : (w2 & 0xffff);
  return mesh.quant.xyz + float3(float(x), float(y), float(z)) * mesh.quant.w;
}

// Where this frame put the deformed vertices of visible entry `entry`, as a **pool vertex
// index**, or k_no_pool_slot when the instance is rigid, the frame has no pool, or the entry did
// not fit the budget. Resolved once per cluster by every reader — a workgroup, a draw instance,
// a resolve pixel's triangle — and then handed to `load_position` for each of its vertices.
//
// `entry` is the index into the **whole** visible list (the visibility id's high bits), not into
// one run of it, because the table is one array over the frame's three runs and every view.
uint deform_base(MeshDesc mesh, InstanceDesc instance, uint entry) {
  if (instance.deform == k_invalid_deform || mesh.deform_slots == 0) return k_no_pool_slot;
  uint* slots = (uint*)mesh.deform_slots;
  return slots[entry];
}

// True when this instance's positions could come from the pool. It says nothing about whether
// this frame found room for a particular cluster; `deform_base` answers that.
bool is_deformed(MeshDesc mesh, InstanceDesc instance) {
  return instance.deform != k_invalid_deform && mesh.deform_slots != 0;
}

// **Every** position read of a scene goes through this (docs/plan/04-renderer.md §4.3). `base` is
// what `deform_base` answered for the entry being drawn and `first` is the cluster's
// `vertex_offset`, so the pool slot is the vertex's position *within its cluster* — which is what
// a per-frame suballocation makes it. `k_no_pool_slot` is the rest pose off the mesh's 16-bit
// grid, and it covers three cases with one branch: a rigid instance, a frame with no pool, and a
// deformed cluster the pool budget had no room for.
float3 load_position(MeshDesc mesh, uint base, uint first, uint local) {
  if (base != k_no_pool_slot) {
    float* pool = (float*)mesh.deform_pool;
    const uint slot = (base + local) * 3;
    return float3(pool[slot], pool[slot + 1], pool[slot + 2]);
  }
  return load_quantized_position(mesh, first + local);
}

// The octahedral normal packing, the inverse of geometry::encode_normal_oct / decode_normal_oct.
// It is here rather than in the two files that want it because the deform chain **writes** the
// packing the resolve **reads**, and a pair of encoders in two files is a pair that can drift.
// `material.slang` keeps its own decoder for the rest attribute stream, deliberately untouched:
// that one is on the path of every existing picture.
float3 decode_oct_normal(uint packed) {
  const float x = float(int(packed << 16) >> 16) / 32767.0;
  const float y = float(int(packed) >> 16) / 32767.0;
  float3 n = float3(x, y, 1.0 - abs(x) - abs(y));
  if (n.z < 0.0) {
    n.xy = float2((1.0 - abs(y)) * (x < 0.0 ? -1.0 : 1.0), (1.0 - abs(x)) * (y < 0.0 ? -1.0 : 1.0));
  }
  return normalize(n);
}

uint encode_oct_normal(float3 n) {
  const float l1 = abs(n.x) + abs(n.y) + abs(n.z);
  float2 p = l1 > 0.0 ? n.xy / l1 : float2(0.0, 0.0);
  if (n.z < 0.0) {
    p = float2((1.0 - abs(p.y)) * (p.x < 0.0 ? -1.0 : 1.0),
               (1.0 - abs(p.x)) * (p.y < 0.0 ? -1.0 : 1.0));
  }
  const int x = int(round(clamp(p.x, -1.0, 1.0) * 32767.0));
  const int y = int(round(clamp(p.y, -1.0, 1.0) * 32767.0));
  return (uint(x) & 0xffffu) | ((uint(y) & 0xffffu) << 16);
}

// The deformed shading normal of pool vertex `base + local`, or the rest one when this frame
// carries no normal pool or this entry has no block. `normal_pool` is `ResolveParams::normal_pool`
// or `DeformParams::normal_pool`; both are the same array.
float3 load_pool_normal(uint64_t normal_pool, uint base, uint local, float3 rest) {
  if (normal_pool == 0 || base == k_no_pool_slot) return rest;
  uint* packed = (uint*)normal_pool;
  return decode_oct_normal(packed[base + local]);
}

// The vertex path's indexed draw of one hardware run: word offsets into gfx::VertexDrawHeader (64
// bytes). Its records (gfx::VertexDrawRecord, a uint4 per pair slot) and its index array are
// buffers of their own. cluster_cull.slang allocates into it, vertex_expand.slang writes the
// indices, and cluster_vertex_indexed.slang draws from it; the offsets are written down once, here.
static const uint k_vertex_draw_index_count = 0;  // VkDrawIndexedIndirectCommand: words 0..4
static const uint k_vertex_draw_cursor = 5;       // triangles allocated, fitting or not
static const uint k_vertex_draw_fit_end = 6;      // atomic min of the overflowing survivors' starts
static const uint k_vertex_draw_capacity = 7;     // triangles the index array holds
static const uint k_vertex_draw_fallback_instances = 9;  // of the fallback's draw, words 8..11
static const uint k_vertex_draw_expand_groups = 12;      // vertex_expand's dispatch, words 12..14
static const uint k_vertex_draw_overflow = 15;           // survivors the fallback draws

// Entry `index` of the visible list. A null list is the identity scene the direct draws use:
// instance 0 and the cluster in index order, which is what a single-mesh draw without culling
// wants, and there entry i is pair i too (`pair_of`, below).
uint2 visible_entry(uint64_t visible, uint index) {
  if (visible == 0) return uint2(0, index);
  uint2* entries = (uint2*)visible;
  return entries[index];
}

// InstanceDesc::flags bit 7 (gfx::k_instance_static_rt): the instance's ray tracing structure is
// its mesh's **static** one, built once at load from the rigid distance form's fixed cut
// (renderer.md, "Static structures for rigid forms"). Its hits carry the cluster's index within the
// mesh as their geometry index, not a visible entry.
static const uint k_instance_static_rt = 128u;

// The {instance, cluster} a ray's hit names. `geometry` is the hit's geometry index — with the
// KHR path's per-instance base already added — and `instance_id` the top-level instance's custom
// index, which is the scene instance. A hit on a static structure is the cluster `geometry` of its
// instance's mesh; any other is the visible entry `geometry`. `is_static` says which it was, since
// a static structure holds no shadow caster run.
uint2 hit_pair(uint64_t visible, uint64_t instances, uint64_t meshes, uint geometry,
               uint instance_id, out bool is_static) {
  is_static = false;
  if (instances != 0 && meshes != 0) {
    InstanceDesc* table = (InstanceDesc*)instances;
    const InstanceDesc instance = table[instance_id];
    if ((instance.flags & k_instance_static_rt) != 0) {
      MeshDesc* mesh_table = (MeshDesc*)meshes;
      is_static = true;
      return uint2(instance_id, mesh_table[instance.mesh].first_cluster + geometry);
    }
    // A cached structure (below) names its cluster within the mesh, like a static one.
    if ((geometry & k_hit_cached) != 0) {
      MeshDesc* mesh_table = (MeshDesc*)meshes;
      is_static = true;
      return uint2(instance_id,
                   mesh_table[instance.mesh].first_cluster + (geometry & k_hit_cached_cluster));
    }
  }
  return visible_entry(visible, geometry);
}

// **A hit on the resident cluster structure cache** (renderer.md, "The resident cluster structure
// cache"; gfx::ClusterCacheTables). A cached structure is shared by every instance of its mesh and
// every frame that draws it, so it cannot name a visible entry: its geometry index is the cluster's
// index within its mesh with `gfx::k_cluster_cache_geometry` (bit 23) set, and
// `gfx::k_cluster_cache_caster` (bit 22) for its shadow-caster form. The frame's own records stay
// under bit 23 while a cache exists. `hit_visible_entry` hands such an index on with bit 31 set —
// a visible entry never reaches it — and `hit_pair` decodes it to `{instance, mesh.first_cluster +
// index}`, the pair the rasterizer drew. A cached hit is a rigid instance's or a field instance's at
// rest (R152): neither has a pool block, so nothing needs its visible entry, and nothing may look a
// block up by the marked index (`fetch_triangle`, material.slang; R583).
static const uint k_hit_cached = 0x80000000u;
static const uint k_hit_cached_cluster = (1u << 22) - 1;  // the cluster within its mesh
static const uint k_cache_geometry_bit = 1u << 23;      // gfx::k_cluster_cache_geometry
static const uint k_cache_caster_bit = 1u << 22;        // gfx::k_cluster_cache_caster

// Whether what `hit_visible_entry` answered is a cached structure's caster form.
bool hit_cached_caster(uint entry) {
  return (entry & k_hit_cached) != 0 && (entry & k_cache_caster_bit) != 0;
}

// Compact per-frame indices recover the rasterizer's entry, including its pool block.
// Static forms keep their mesh-local index and do not read the frame's table; a cached structure's
// index comes back marked (above).
uint hit_visible_entry(uint64_t entries, uint64_t instances, uint geometry, uint instance_id) {
  if (entries == 0) return geometry;
  InstanceDesc* table = (InstanceDesc*)instances;
  if ((table[instance_id].flags & k_instance_static_rt) != 0) return geometry;
  if ((geometry & k_cache_geometry_bit) != 0) return k_hit_cached | geometry;
  return ((uint*)entries)[geometry];
}

// The scene's pair index of `cluster` drawn by `instance`: the inverse of the cull pass's
// `first_cluster + (pair - first_pair)`. It is what the visibility id carries in its high 24 bits,
// so that the id is a function of the scene alone — the same for every run of the visible list,
// every occlusion pass, every rasterizer and every frame — and a depth tie, which the 64-bit atomic
// max settles on the id, goes to the larger (pair, triangle) whatever order the pairs were drawn
// in. A null visible list draws instance 0's clusters in index order, and there the pair *is* the
// cluster, because the first instance's pairs start at 0 and the first mesh's clusters do too.
uint pair_of(InstanceDesc instance, MeshDesc mesh, uint cluster) {
  return instance.first_pair + (cluster - mesh.first_cluster);
}

// The visible entry a pixel's pair was drawn as this frame, which is where everything kept per
// entry is found — a deformed instance's block of the pool above all; the {instance, cluster} is
// the scene's pair table's to give, in one load instead of two. `pair_entries` is this view's
// table, written by the cull pass for every pair it drew; 0, with a null visible list, means the
// entry is the pair.
uint entry_of_pair(uint64_t pair_entries, uint pair) {
  if (pair_entries == 0) return pair;
  uint* entries = (uint*)pair_entries;
  return entries[pair];
}

// The instance that owns pair `pair`: the last one whose first_pair is at or below it. The
// instances are in order, so this is a plain binary search over the prefix sum.
uint instance_of_pair(InstanceDesc* instances, uint instance_count, uint pair) {
  uint lo = 0;
  uint hi = instance_count - 1;
  while (lo < hi) {
    const uint mid = (lo + hi + 1) >> 1;
    if (instances[mid].first_pair <= pair) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo;
}

// The sign of the instance's determinant: -1 for a placement that mirrors (an odd number of
// negative scales), +1 otherwise. A select on a value of the instance, not a branch.
float instance_handedness(InstanceDesc instance) {
  const float3 c0 = float3(instance.rows[0].x, instance.rows[1].x, instance.rows[2].x);
  const float3 c1 = float3(instance.rows[0].y, instance.rows[1].y, instance.rows[2].y);
  const float3 c2 = float3(instance.rows[0].z, instance.rows[1].z, instance.rows[2].z);
  return dot(c0, cross(c1, c2)) < 0.0 ? -1.0 : 1.0;
}

// A direction in the instance's frame, for normals: the **outward** one. The cofactor matrix of
// the upper-left 3x3 (its columns are the cross products of the linear part's columns) is the
// adjugate transpose, the inverse transpose scaled by the determinant, so normalizing afterwards
// makes the division unnecessary and the uniform-scale case needs no special path; but under a
// mirror the determinant is negative and the cofactor normal points **into** the surface (for
// scale (-1, 1, 1) it maps +x to +x). It is turned by the determinant's sign, which the first cross
// product already holds, so a mirroring instance's normal is the mirror image of the asset's. The
// resolve's turn towards the geometric normal hid the inward one on a plain surface and turned a
// normal-mapped one's relief over on both axes (R202; docs/subsystems/gfx.md, "A mirroring
// instance").
float3 transform_normal(InstanceDesc instance, float3 n) {
  const float3 c0 = float3(instance.rows[0].x, instance.rows[1].x, instance.rows[2].x);
  const float3 c1 = float3(instance.rows[0].y, instance.rows[1].y, instance.rows[2].y);
  const float3 c2 = float3(instance.rows[0].z, instance.rows[1].z, instance.rows[2].z);
  const float3 x12 = cross(c1, c2);
  const float3 cofactor = x12 * n.x + cross(c2, c0) * n.y + cross(c0, c1) * n.z;
  return normalize(dot(c0, x12) < 0.0 ? -cofactor : cofactor);
}

#endif  // ENGINE_SCENE_SLANG

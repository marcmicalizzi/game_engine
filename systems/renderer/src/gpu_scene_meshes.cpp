// Meshes that come and go (docs/subsystems/renderer.md, "Meshes that come and go"; roadmap R142):
// the GPU scene's room for a tile's mesh, its admission and its retirement.
//
// **Why reserved room, in the scene's own buffers.** Every mesh of a scene lives in one set of
// buffers with scene-wide offsets baked into `geometry::ClusterDesc`, and every shader that reads
// geometry — the three rasterizers, the resolve, the pool pass, the ray tracing chain's records —
// takes those buffers' addresses once. A mesh that arrives after the load therefore goes where a
// terrain ring's chunk goes (renderer.md, "The rings in the scene"): into room the scene made when
// it was, by a copy the next frame records after every frame in flight and before anything that
// reads geometry. The two alternatives were weighed and left: a second set of buffers per mesh
// would put an address per stream in `gfx::MeshDesc`, which is full at 64 bytes and read per
// position, and in the chain's build records; relocation (growing the buffers and moving the
// scene) is a wait for the device and a copy of everything resident, on the frame that wanted a
// tile. Room costs its bytes whether or not a mesh is in it, which is why it is a budget
// (`renderer.meshes.budget_mib`) and why a scene none of whose generators hands a mesh with a tile
// (`SceneData::tile_meshes`) makes none.
//
// **One arena, laid out by clusters.** The cluster arena is first-fit over free runs; a cluster of
// the arena owns a fixed run of the vertex and triangle streams — the scene's per-cluster limits,
// `ClusterLodOptions::max_vertices` and `max_triangles` — so a mesh's vertices and triangles are at
// the offsets its cluster run gives and there is one free list to fragment, not three that
// fragment differently. What that costs is the slack of clusters that are not full, which the
// budget counts (`MeshRoom::cluster_bytes` is the worst case): a refusal is then a statement about
// clusters alone, which is what the world's residency decides by. It is also what makes a mesh
// movable by its cluster run alone (R222; gpu_scene_mesh_moves.cpp): every stream slides by the
// same number of clusters.

#include "mesh_mover.h"
#include "texture_bound_reserve.h"  // W385: what an admission pushes and names, at the most

#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <core/profiling/startup_trace.h>  // stages only: timing, never logic
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/material_sampling.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/surface_reflect.h>

#include <algorithm>
#include <cstring>
#include <pending_copies.h>
#include <renderer_log.h>
#include <string>

namespace engine::renderer {

namespace {

tunables::Int meshes_budget_mib{
    "renderer.meshes.budget_mib", 256, 0, 16'384,
    "MiB of device memory a streamed scene reserves for meshes that arrive with their tiles "
    "(the cluster arena and the vertices and triangles it owns; 0: none, and a tile's mesh is "
    "refused). Only a scene with a generator that hands meshes with its tiles reserves it"};

tunables::Int meshes_slots{
    "renderer.meshes.slots", 4'096, 0, 65'536,
    "Meshes that arrived with their tiles a streamed scene holds at once, at most (64 bytes of "
    "the mesh table each)"};

tunables::Int meshes_max_clusters{
    "renderer.meshes.max_clusters", 4'096, 1, 1'048'576,
    "Clusters one mesh that arrives with a tile may have, at most (the ray tracing chain's "
    "per-instance tables are sized by it; a larger mesh is refused by name)"};

constexpr u64 aligned16(u64 v) noexcept { return (v + 15) & ~u64{15}; }

}  // namespace

bool GpuScene::wants_mesh_room(bool dynamic, bool streamed, bool tile_meshes) noexcept {
  return dynamic && !streamed && tile_meshes && meshes_budget_mib.get() > 0 &&
         meshes_slots.get() > 0;
}

bool GpuScene::lay_out_mesh_slots(std::string* error) {
  mesh_room_ = MeshRoom{};
  mesh_use_ = MeshUse{};
  mesh_slots_.clear();
  mesh_texture_keys_ = Vector<u64>{};
  free_mesh_clusters_.clear();
  free_mesh_materials_.clear();
  specular_refusals_said_.clear();  // a scene's life: said again by the next scene, never this one
  if (!wants_mesh_room(dynamic_, streamed_, data_->tile_meshes)) return true;
  const u64 budget = static_cast<u64>(meshes_budget_mib.get()) * 1024 * 1024;
  const u32 slot_count = static_cast<u32>(meshes_slots.get());
  mesh_cluster_vertices_ = std::max<u32>(data_->mesh_options.lod.max_vertices, 1u);
  mesh_cluster_triangles_ = std::max<u32>(data_->mesh_options.lod.max_triangles, 1u);
  const u64 cluster_bytes =
      sizeof(geometry::ClusterDesc) + sizeof(geometry::ClusterLodDesc) + sizeof(u32) +
      u64{mesh_cluster_vertices_} *
          (6 + sizeof(geometry::VertexAttributes) + (ray_tracing_ ? sizeof(Vec3) : 0)) +
      u64{mesh_cluster_triangles_} * (sizeof(u32) + (ray_tracing_ ? 3 : 0));
  // The compaction's scratch comes out of the same budget (R222; 0 with the switch off): the
  // streams of the clusters one plan moves, but the descriptors, which are staged.
  const u64 scratch = u64{MeshMover::make(*this, budget / cluster_bytes)} *
                      (cluster_bytes - sizeof(geometry::ClusterDesc));
  u64 arena = (budget - scratch) / cluster_bytes;
  // A cluster's vertex and triangle offsets are 32-bit and scene-wide, and a cluster index too.
  const u64 offset_room = 0xffff'ffffull - 4;
  const u64 by_vertices = vertex_capacity_ < offset_room
                              ? (offset_room - vertex_capacity_) / mesh_cluster_vertices_
                              : 0;
  const u64 by_triangles = triangle_capacity_ < offset_room
                               ? (offset_room - triangle_capacity_) / mesh_cluster_triangles_
                               : 0;
  arena = std::min({arena, by_vertices, by_triangles, offset_room - cluster_count_});
  if (arena == 0) {
    if (error != nullptr) {
      *error = "renderer.meshes.budget_mib (" + std::to_string(meshes_budget_mib.get()) +
               ") holds no cluster of a mesh that arrives with a tile (" +
               std::to_string(cluster_bytes) + " bytes each)";
    }
    return false;
  }
  mesh_room_.first_mesh = data_->parts.size() + slot_parts_.size();
  mesh_room_.slots = slot_count;
  mesh_room_.clusters = static_cast<u32>(arena);
  mesh_room_.max_clusters =
      std::min(static_cast<u32>(meshes_max_clusters.get()), mesh_room_.clusters);
  // Its materials and the default after them: two a slot on average, a few dozen at least.
  mesh_room_.materials = std::max<u32>(64u, slot_count * 2u);
  mesh_room_.cluster_bytes = cluster_bytes;
  mesh_room_.bytes = arena * cluster_bytes + scratch + u64{slot_count} * sizeof(gfx::MeshDesc) +
                     u64{mesh_room_.materials} * sizeof(gfx::ResolveMaterial);
  mesh_part_base_ = slot_parts_.size();
  mesh_cluster_base_ = cluster_count_;
  mesh_vertex_base_ = vertex_capacity_;
  mesh_triangle_base_ = triangle_capacity_;
  // An empty slot is a mesh with no clusters at the arena's start: an instance cannot name it (the
  // tail refuses a mesh that is not resident), and a pair that did would be past its clusters.
  for (u32 s = 0; s < slot_count; ++s) {
    geometry::ClusterMeshPart part;
    part.first_cluster = mesh_cluster_base_;
    part.first_vertex = static_cast<u32>(mesh_vertex_base_);
    slot_parts_.push_back(part);
  }
  cluster_count_ += mesh_room_.clusters;
  vertex_capacity_ += arena * mesh_cluster_vertices_;
  triangle_capacity_ += arena * mesh_cluster_triangles_;
  mesh_slots_.resize(slot_count);
  // The free lists at the most they can hold (a run between every two resident meshes, and one
  // more while `give_range` inserts before it merges), so an admission or a retirement allocates
  // nothing for them; and a record per slot, off and on, as a ring's slots reserve.
  free_mesh_clusters_.reserve(slot_count + 2);
  free_mesh_materials_.reserve(slot_count + 2);
  free_mesh_clusters_.push_back(Range{mesh_cluster_base_, mesh_room_.clusters});
  pending_mesh_writes_.reserve(pending_mesh_writes_.capacity() + 2 * slot_count);
  ENGINE_LOG_INFO(log_renderer, "mesh room", log::field("slots", slot_count),
                  log::field("clusters", mesh_room_.clusters),
                  log::field("max_clusters", mesh_room_.max_clusters),
                  log::field("materials", mesh_room_.materials),
                  log::field("bytes", mesh_room_.bytes),
                  log::field("budget_mib", meshes_budget_mib.get()));
  return true;
}

GpuScene::MeshUse GpuScene::mesh_use() const noexcept {
  MeshUse use = mesh_use_;
  use.largest_free = 0;
  for (const Range& run : free_mesh_clusters_)
    use.largest_free = std::max(use.largest_free, static_cast<u32>(run.count));
  use.bytes = u64{use.clusters} * mesh_room_.cluster_bytes;
  return use;
}

// **The mesh alone, then the reservations as a total** (R218): the world's residency asks for a
// mesh beside what nearer meshes being built again have reserved (`world::TileMeshes::room_for`).
// The mesh is held to the limit one mesh has and to a run of its own; the reservations only to the
// room's free clusters and materials, since each will take a run of its own when it is admitted —
// and one that fragmentation leaves without a run is refused then and built again later. Until
// R218 the caller handed the sum over as one mesh's count, so two large meshes built again (a
// forest tree is about 1,850 clusters) were past `max_clusters` together and refused a third in an
// empty room.
bool GpuScene::mesh_fits(u32 cluster_count, u32 material_count, u64 reserved_clusters,
                         u64 reserved_materials) const noexcept {
  if (cluster_count == 0 || cluster_count > mesh_room_.max_clusters) return false;
  if (u64{cluster_count} + reserved_clusters + mesh_use_.clusters > mesh_room_.clusters ||
      u64{material_count} + reserved_materials + mesh_use_.materials > mesh_room_.materials) {
    return false;
  }
  bool room = false;
  for (const Range& run : free_mesh_clusters_)
    room = room || run.count >= cluster_count;
  if (!room) return false;
  for (const Range& run : free_mesh_materials_)
    if (run.count >= material_count) return true;
  return false;
}

bool GpuScene::mesh_resident(u32 mesh) const noexcept {
  return mesh >= mesh_room_.first_mesh && mesh - mesh_room_.first_mesh < mesh_slots_.size() &&
         mesh_slots_[mesh - mesh_room_.first_mesh].loaded;
}

u32 GpuScene::mesh_first_cluster(u32 mesh) const noexcept {
  return mesh < data_->parts.size() + slot_parts_.size() ? part_of(mesh).first_cluster : 0u;
}

u32 GpuScene::mesh_cluster_count(u32 mesh) const noexcept {
  return mesh < data_->parts.size() + slot_parts_.size() ? part_of(mesh).cluster_count : 0u;
}

// Where a mesh's texture keys are kept: by the first of its material entries, five an entry, which
// is the most textures an entry's material names.
u32 GpuScene::mesh_keys_at(const MeshSlot& slot) const noexcept {
  return static_cast<u32>(slot.materials.offset - mesh_material_base_arena_) *
         k_mesh_textures_a_material;
}

bool GpuScene::stage_bytes(u64 bytes, gfx::BufferResource& staging, u64& at, std::string* error) {
  at = 0;
  if (ring_take(bytes, at)) {
    staging = staging_ring_;
    return true;
  }
  // No room in the ring (a whole fill at once), or none made: a buffer of its own, which the frame
  // that copies from it retires. A device buffer made on the calling thread (a commit, a texture
  // bound promotion, the load), so a stage of the trace of its own
  // (W285; renderer.md, "What a hand-over's parts cost").
  bool made = false;
  {
    ENGINE_STARTUP_STAGE("staging buffer");
    profiling::trace_count(bytes);
    made = gfx::create_buffer(*device_, bytes, gfx::BufferUsage::TransferSrc, true, staging, error);
  }
  if (!made) return false;
  if (staging_ring_.mapped != nullptr) {
    ++ring_overflows_;
    ring_overflow_bytes_ += bytes;
  }
  pending_staging_.push_back(staging);
  return true;
}

bool GpuScene::admit_mesh(u32 mesh, const PlacementMeshData& data, std::string* error) {
  admit_held_ = 0;  // R402: set again below only when the gate holds this one
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = std::move(sentence);
    return false;
  };
  const std::string& name = data.source.path;
  if (mesh_room_.slots == 0) {
    return fail(name + ": the scene has no room for a mesh that arrives with a tile (" +
                (streamed_
                     ? std::string("it is drawn from geometry pages")
                     : std::string("renderer.meshes.budget_mib or renderer.meshes.slots is 0, "
                                   "or no generator of the scene hands one")) +
                ")");
  }
  if (mesh < mesh_room_.first_mesh || mesh - mesh_room_.first_mesh >= mesh_slots_.size())
    return fail(name + ": mesh " + std::to_string(mesh) + " is not one of the scene's mesh slots");
  const u32 s = mesh - mesh_room_.first_mesh;
  MeshSlot& slot = mesh_slots_[s];
  if (slot.loaded) return fail(name + ": mesh slot " + std::to_string(s) + " holds a mesh");
  const geometry::ClusterMesh& source = data.lod.mesh;
  const u32 nc = source.clusters.size();
  const u64 nv = source.vertices.size();
  const u64 nt = source.triangles.size();
  const u32 nm = mesh_materials(data);
  if (nc == 0) return fail(name + ": a mesh with no clusters");
  if (nc > mesh_room_.max_clusters) {
    return fail(name + ": " + std::to_string(nc) +
                " clusters, more than a mesh that arrives with " + "a tile may have (" +
                std::to_string(mesh_room_.max_clusters) +
                "; renderer.meshes.max_clusters, within renderer.meshes.budget_mib)");
  }
  if (nv > u64{nc} * mesh_cluster_vertices_ || nt > u64{nc} * mesh_cluster_triangles_ ||
      source.quantized.size() < nv * 3 || source.attributes.size() != nv ||
      data.lod.lod.size() != nc || data.source.part_of_cluster.size() != nc) {
    return fail(name + ": its clusters are not the scene's (" + std::to_string(nv) +
                " vertices and " + std::to_string(nt) + " triangles in " + std::to_string(nc) +
                " clusters of at most " + std::to_string(mesh_cluster_vertices_) + " and " +
                std::to_string(mesh_cluster_triangles_) + ")");
  }
  if (data.textures.size() > nm * k_mesh_textures_a_material) {
    return fail(name + ": it names " + std::to_string(data.textures.size()) +
                " textures, and its " + std::to_string(nm - 1) + " materials sample at most " +
                std::to_string(k_mesh_textures_a_material) + " each");
  }
  // **The materials, made as the load makes its own** (`fill_material`; texture.md, "Textures that
  // arrive after the load"): with their textures when every image a material samples is in the
  // scene's table — the caller acquired them, or the load holds them — and with their constants
  // otherwise, all or none as the load's rule is. Made before any room is taken, so a failure
  // leaves nothing to give back. The two lists are the scene's, kept from one admission to the next
  // (W385): under a texture ceiling they are reserved at the load, and without one they grow to the
  // largest mesh and stay.
  const assets::MeshData& mesh_data = data.source.data;
  const u32 own = nm - 1;
  Vector<TextureInfo>& image_info = admit_images_;
  image_info.clear();
  image_info.resize(mesh_data.images.size());
  bool built = !data.textures.empty();
  for (const PlacementTexture& texture : data.textures) {
    if (texture.image < image_info.size() && find_texture(texture.key, image_info[texture.image]))
      continue;
    built = false;
    break;
  }
  if (!built) {
    for (TextureInfo& info : image_info)
      info = TextureInfo{};
    const bool wanted = !data.textures.empty() || !data.textures_why.empty();
    if (wanted && !texture_refusal_said_) {
      texture_refusal_said_ = true;  // once a scene: the world's residency says each change
      ENGINE_LOG_WARN(log_renderer, "a tile's mesh draws its materials' constants",
                      log::field("mesh", name),
                      log::field("reason", data.textures_why.empty()
                                               ? std::string("a texture it names is not in the "
                                                             "scene's table (acquire_texture)")
                                               : data.textures_why));
    }
  }
  const auto info_of = [&](i32 image) {
    return image >= 0 && static_cast<u32>(image) < image_info.size()
               ? image_info[static_cast<u32>(image)]
               : TextureInfo{};
  };
  Vector<gfx::ResolveMaterial>& made = admit_records_;
  made.clear();  // every record from its defaults, none from the mesh before
  made.resize(nm);
  u32 zeroed = 0;  // materials whose declared reflectance the record drops (R234)
  u32 first_zeroed = 0;
  u32 projection_refused = 0;  // materials whose projection is refused (R236), said once a mesh
  u32 first_unprojected = 0;
  const char* projection_reason = nullptr;
  u32 undeclared = 0;  // R378: `k_scene_fact_*` this mesh asks of pipelines the scene lacks
  for (u32 m = 0; m < own; ++m) {
    assets::Material from = mesh_data.materials[m];
    // The masked pipelines are chosen when the scene is made: an alpha-tested material in a scene
    // that was not told to expect one (`tile_meshes_masked`) is drawn opaque, and said.
    if (from.alpha_mode == assets::k_alpha_mask && !has_masked_) {
      from.alpha_mode = assets::k_alpha_opaque;
      ENGINE_LOG_WARN(log_renderer, "an alpha-tested material of a tile's mesh is drawn opaque",
                      log::field("mesh", name), log::field("material", m),
                      log::field("reason",
                                 "no generator of the scene said its tiles hand one "
                                 "(scene_gen::PlacementGeneratorDesc::"
                                 "tile_meshes_masked)"));
    }
    const TextureInfo tex[geometry::k_material_slots] = {
        info_of(from.base_color_image), info_of(from.metallic_roughness_image),
        info_of(from.normal_image), info_of(from.occlusion_image), info_of(from.emissive_image)};
    if (!fill_material(from, built, tex, made[m], error)) return false;
    // Foliage optics need no declaration: a scene with a mesh room keeps the resolve's foliage
    // lines (`upload_materials`, R177; review finding A7), so a tile's foliage material draws from
    // both sides as the load's own would.
    ENGINE_ASSERT((made[m].flags & gfx::k_material_foliage_mask) == 0 || has_foliage_materials_,
                  "a scene with a mesh room keeps its foliage lines");
    // A declared reflectance follows the masked rule (R234): in a scene whose resolve was made
    // without the declared lines, the record is zeroed here, so the pipeline, the record and the
    // path tracer agree on the stand-in's 4 %, and said once a mesh (below).
    const Vec4 declared = made[m].specular;
    if (!has_specular_materials_ &&
        (declared.x != 0.0f || declared.y != 0.0f || declared.z != 0.0f || declared.w != 0.0f)) {
      made[m].specular = Vec4{};
      if (zeroed++ == 0) first_zeroed = m;
      undeclared |= k_scene_fact_specular;
    }
    // A smooth surface's reflection (R71) is chosen from the load's materials, as the stochastic
    // module is: a tile's smooth material in a scene whose load had none draws as before.
    if (gfx::material_reflects(made[m]) && !has_reflective_materials_) {
      ENGINE_LOG_INFO(log_renderer, "a smooth material of a tile's mesh reflects the ambient",
                      log::field("mesh", name), log::field("material", m),
                      log::field("reason",
                                 "no material of the load is under the reflection's roughness, "
                                 "and the resolve was chosen from the load's"));
      // Not under the glossy band (R456), whose bound is wider than a load without it marks by.
      if (!surface_glossy_enabled()) undeclared |= k_scene_fact_reflect;
    }
    // A projection by the surface's facing (R236) where the file asked for it and the scene's
    // resolve was made with the projection's lines, which is chosen from the load's materials as
    // the reflection is: a tile's in a scene whose load had none draws at its UVs, and says so.
    const u32 asked_projection = m < data.source.material_sampling_flags.size()
                                     ? data.source.material_sampling_flags[m]
                                     : 0u;
    if ((asked_projection & geometry::k_material_sampling_projected) != 0) {
      const char* refused =
          has_projected_materials_
              ? gfx::set_projection(
                    made[m],
                    (asked_projection & geometry::k_material_sampling_projected_world) != 0,
                    geometry::material_sampling_tile_mm(asked_projection))
              : "no material of the load is projected, and the resolve was chosen from the load's";
      if (refused != nullptr && projection_refused++ == 0) {
        first_unprojected = m;
        projection_reason = refused;
      }
      if (!has_projected_materials_) undeclared |= k_scene_fact_projection;
    }
    // Stochastic sampling (R131) where the set asked for it and the scene's resolve is the
    // stochastic one, which is chosen from the load's materials when the scene is made.
    const bool stochastic =
        m < data.source.material_sampling_flags.size() &&
        (data.source.material_sampling_flags[m] & geometry::k_material_sampling_stochastic) != 0;
    if (stochastic) {
      const char* refused = has_stochastic_materials_
                                ? fill_stochastic(made[m], from, built, tex)
                                : "no material of the load is stochastic, and the resolve was "
                                  "chosen from the load's";
      if (refused != nullptr) {
        ENGINE_LOG_WARN(log_renderer, "stochastic sampling refused; the material draws plain",
                        log::field("mesh", name), log::field("material", m),
                        log::field("reason", refused));
      }
      // Only the scene's want of the module is undeclared: a refusal of the material's own (its
      // images) would be refused by the stochastic module as well.
      if (!has_stochastic_materials_) undeclared |= k_scene_fact_stochastic;
    }
  }
  // R402 (ADR-0087 decision 6): with a gate, the facts the scene's pipelines lack are made by the
  // queue while the tile keeps what it drew, rather than drawn by the fallbacks above, which are
  // then neither applied nor said. Nothing is staged; the facts are recorded for the next load.
  if (undeclared != 0 && fact_gate_.hold != nullptr &&
      fact_gate_.hold(fact_gate_.context, undeclared)) {
    note_undeclared_facts(data, undeclared);
    admit_held_ = undeclared;
    return fail(name + ": held until the pipelines its materials need are made (R402)");
  }
  // **Said once a mesh for the life of the scene**, by its identity (its source's hash and the path
  // the scene names it by), not once an admission: a streamed world re-admits the same mesh every
  // time its tile comes back. The set grows only when a new mesh is refused, never in a steady
  // frame.
  if (zeroed > 0) {
    const u64 identity =
        hash_combine(data.source.source_hash, hash_bytes(name.data(), name.size()));
    const auto at =
        std::lower_bound(specular_refusals_said_.begin(), specular_refusals_said_.end(), identity);
    if (at == specular_refusals_said_.end() || *at != identity) {
      specular_refusals_said_.insert(at, identity);
      ENGINE_LOG_WARN(log_renderer, "a tile's material is drawn at the stand-in's reflectance",
                      log::field("mesh", name), log::field("material", first_zeroed),
                      log::field("materials", zeroed),
                      log::field("reason",
                                 "no generator of the scene said its tiles hand one "
                                 "(scene_gen::PlacementGeneratorDesc::tile_meshes_specular)"));
    }
  }
  // The projection's refusal (R236) in the same set, under an identity of its own so a mesh that
  // is refused both is told both.
  if (projection_refused > 0) {
    const u64 identity = hash_combine(
        hash_combine(data.source.source_hash, hash_bytes(name.data(), name.size())), 236u);
    const auto at =
        std::lower_bound(specular_refusals_said_.begin(), specular_refusals_said_.end(), identity);
    if (at == specular_refusals_said_.end() || *at != identity) {
      specular_refusals_said_.insert(at, identity);
      ENGINE_LOG_WARN(log_renderer, "projection refused; the material draws at its UVs",
                      log::field("mesh", name), log::field("material", first_unprojected),
                      log::field("materials", projection_refused),
                      log::field("reason", projection_reason));
    }
  }
  // R378: what this mesh brought that the scene's pipelines were not made for, a fact once a mesh
  // (scene_facts.h): drawn by its fallback as said above, counted, and recorded at `destroy` so
  // the next load makes it before its first frame.
  if (undeclared != 0) note_undeclared_facts(data, undeclared);
  made[own].albedo = Vec4{0.8f, 0.8f, 0.8f, 0.6f};  // the load's default for a part with none
  if (!take_range(free_mesh_clusters_, nc, slot.clusters)) {
    return fail(name + ": the mesh room has no run of " + std::to_string(nc) +
                " clusters free (renderer.meshes.budget_mib)");
  }
  if (!take_range(free_mesh_materials_, nm, slot.materials)) {
    give_range(free_mesh_clusters_, slot.clusters);
    slot.clusters = Range{};
    return fail(name + ": the mesh room has no run of " + std::to_string(nm) +
                " materials free (renderer.meshes.slots)");
  }
  const u64 c0 = slot.clusters.offset;
  const u64 v0 = mesh_vertex_base_ + (c0 - mesh_cluster_base_) * mesh_cluster_vertices_;
  const u64 t0 = mesh_triangle_base_ + (c0 - mesh_cluster_base_) * mesh_cluster_triangles_;
  // One staging run for the mesh, its streams one after another at 16-byte offsets, as a ring's
  // chunk is staged (`stage_chunk`), with its material indices and its materials after them.
  const u64 at_clusters = 0;
  const u64 at_lods = aligned16(at_clusters + u64{nc} * sizeof(geometry::ClusterDesc));
  const u64 at_quant = aligned16(at_lods + u64{nc} * sizeof(geometry::ClusterLodDesc));
  const u64 at_attributes = aligned16(at_quant + nv * 6);
  const u64 at_triangles = aligned16(at_attributes + nv * sizeof(geometry::VertexAttributes));
  const u64 at_vertices = aligned16(at_triangles + nt * sizeof(u32));
  const u64 at_indices = aligned16(at_vertices + (ray_tracing_ ? nv * sizeof(Vec3) : 0));
  const u64 at_cluster_materials = aligned16(at_indices + (ray_tracing_ ? nt * 3 : 0));
  const u64 at_materials = aligned16(at_cluster_materials + u64{nc} * sizeof(u32));
  const u64 total = aligned16(at_materials + u64{nm} * sizeof(gfx::ResolveMaterial));
  gfx::BufferResource staging;
  u64 ring_at = 0;
  if (!stage_bytes(total, staging, ring_at, error)) {
    give_range(free_mesh_clusters_, slot.clusters);
    give_range(free_mesh_materials_, slot.materials);
    slot.clusters = slot.materials = Range{};
    return false;
  }
  u8* base = static_cast<u8*>(staging.mapped) + ring_at;
  auto* clusters_out = reinterpret_cast<geometry::ClusterDesc*>(base + at_clusters);
  for (u32 c = 0; c < nc; ++c) {
    clusters_out[c] = source.clusters[c];
    clusters_out[c].vertex_offset += static_cast<u32>(v0);
    clusters_out[c].triangle_offset += static_cast<u32>(t0);
  }
  if (mesh_mover_ != nullptr)  // R222
    MeshMover::note_admitted(*this, slot.clusters.offset, slot.clusters.count, clusters_out);
  std::memcpy(base + at_lods, data.lod.lod.data(), u64{nc} * sizeof(geometry::ClusterLodDesc));
  std::memcpy(base + at_quant, source.quantized.data(), nv * 6);
  std::memcpy(base + at_attributes, source.attributes.data(),
              nv * sizeof(geometry::VertexAttributes));
  std::memcpy(base + at_triangles, source.triangles.data(), nt * sizeof(u32));
  if (ray_tracing_) {
    std::memcpy(base + at_vertices, source.vertices.data(), nv * sizeof(Vec3));
    u8* indices = base + at_indices;  // `gfx::pack_cluster_indices`' bytes, as a chunk's are
    for (u64 t = 0; t < nt; ++t) {
      const u32 triangle = source.triangles[static_cast<u32>(t)];
      indices[t * 3 + 0] = static_cast<u8>(triangle & 0xffu);
      indices[t * 3 + 1] = static_cast<u8>((triangle >> 8) & 0xffu);
      indices[t * 3 + 2] = static_cast<u8>((triangle >> 16) & 0xffu);
    }
  }
  // Each cluster's material, local to the mesh's run of the table as the load writes it: the
  // material of the cluster's part, or the default after the mesh's own for a part that names none.
  auto* cluster_material = reinterpret_cast<u32*>(base + at_cluster_materials);
  for (u32 c = 0; c < nc; ++c) {
    const u32 part = data.source.part_of_cluster[c];
    const i32 material =
        part < data.source.part_material.size() ? data.source.part_material[part] : -1;
    cluster_material[c] =
        material >= 0 && static_cast<u32>(material) < own ? static_cast<u32>(material) : own;
  }
  std::memcpy(base + at_materials, made.data(), u64{nm} * sizeof(gfx::ResolveMaterial));
  // A reference on each texture its materials sample, for as long as the mesh is resident: the
  // caller's own (taken to have the texture in before the mesh) can go once this returns. The keys
  // are kept at the place the mesh's run of the material arena gives them, five an entry, so no
  // slot has a list to grow (W385).
  slot.textures = 0;
  if (built) {
    const u32 at = mesh_keys_at(slot);
    if (mesh_texture_keys_.size() < at + data.textures.size())
      mesh_texture_keys_.resize(at + data.textures.size());
    for (const PlacementTexture& texture : data.textures) {
      PlacementTexture named;  // the key alone: it is resident, so no bytes are asked for
      named.image = texture.image;
      named.key = texture.key;
      if (acquire_texture(named, nullptr) == TextureAdmit::held)
        mesh_texture_keys_[at + slot.textures++] = named.key;
    }
  }

  [[maybe_unused]] const u32 copies_before = pending_geometry_.size();
  const auto copy = [&](const gfx::BufferResource& dst, u64 src, u64 dst_offset, u64 size) {
    if (size == 0) return;
    pending_geometry_.push_back(TerrainUpdate::GeometryCopy{
        staging.buffer, dst.buffer, gfx::BufferCopy{ring_at + src, dst_offset, size}});
  };
  copy(clusters, at_clusters, c0 * sizeof(geometry::ClusterDesc),
       u64{nc} * sizeof(geometry::ClusterDesc));
  copy(lods, at_lods, c0 * sizeof(geometry::ClusterLodDesc),
       u64{nc} * sizeof(geometry::ClusterLodDesc));
  copy(quantized, at_quant, v0 * 6, nv * 6);
  copy(attributes, at_attributes, v0 * sizeof(geometry::VertexAttributes),
       nv * sizeof(geometry::VertexAttributes));
  copy(triangles, at_triangles, t0 * sizeof(u32), nt * sizeof(u32));
  if (ray_tracing_) {
    copy(vertices, at_vertices, v0 * sizeof(Vec3), nv * sizeof(Vec3));
    copy(indices8, at_indices, t0 * 3, nt * 3);
  }
  copy(cluster_materials, at_cluster_materials, c0 * sizeof(u32), u64{nc} * sizeof(u32));
  copy(materials, at_materials, slot.materials.offset * sizeof(gfx::ResolveMaterial),
       u64{nm} * sizeof(gfx::ResolveMaterial));
  ENGINE_ASSERT(pending_geometry_.size() - copies_before <= k_mesh_copies,
                "a mesh's copies are what the pending list is reserved by (W385)");
  pending_geometry_bytes_ += total;
  // W167: records naming a texture the residency holds are kept with it, so a swap rewrites them.
  texture_bound_admitted(static_cast<u32>(slot.materials.offset),
                         std::span<const gfx::ResolveMaterial>(made.data(), nm));
  // W170: and what it samples of them, so that the bound sees the instances that will name it.
  texture_bound_learn(mesh, static_cast<u32>(slot.materials.offset), data);

  // The mesh's record: the scene's addresses (the slot's record has them from `create`), this
  // mesh's grid and its run of the cluster array. The frame that copies the streams writes it.
  geometry::ClusterMeshPart& part = slot_parts_[mesh_part_base_ + s];
  part = data.part;
  part.first_cluster = static_cast<u32>(c0);
  part.cluster_count = nc;
  part.first_vertex = static_cast<u32>(v0);
  gfx::MeshDesc& desc = mesh_descs_[mesh];
  desc.quant = Vec4{data.part.quant_origin, data.part.quant_scale};
  desc.first_cluster = static_cast<u32>(c0);
  desc.cluster_count = nc;
  pending_mesh_writes_.push_back(mesh);
  if (mesh_material_base_.size() <= mesh) mesh_material_base_.resize(mesh + 1, 0u);
  mesh_material_base_[mesh] = static_cast<u32>(slot.materials.offset);
  slot.payload = total;
  slot.loaded = true;
  ++mesh_use_.meshes;
  mesh_use_.clusters += nc;
  mesh_use_.materials += nm;
  mesh_use_.payload_bytes += total;
  mesh_use_.staged_bytes += total;
  ++mesh_use_.admitted;
  return true;
}

void GpuScene::retire_mesh(u32 mesh) noexcept {
  if (!mesh_resident(mesh)) return;
  const u32 s = mesh - mesh_room_.first_mesh;
  MeshSlot& slot = mesh_slots_[s];
  // No cluster from the next frame on; the frames in flight that drew it read streams nothing
  // overwrites before the copy that reuses them, which waits for those frames (as a ring's slot).
  geometry::ClusterMeshPart& part = slot_parts_[mesh_part_base_ + s];
  mesh_use_.clusters -= part.cluster_count;
  mesh_use_.materials -= static_cast<u32>(slot.materials.count);
  mesh_use_.payload_bytes -= slot.payload;
  --mesh_use_.meshes;
  ++mesh_use_.retired;
  part = geometry::ClusterMeshPart{};
  part.first_cluster = mesh_cluster_base_;
  part.first_vertex = static_cast<u32>(mesh_vertex_base_);
  gfx::MeshDesc& desc = mesh_descs_[mesh];
  desc.first_cluster = mesh_cluster_base_;
  desc.cluster_count = 0;
  pending_mesh_writes_.push_back(mesh);
  // What it staged since the last recorded frame goes with its runs (R441; pending_copies.h): the
  // mesh that takes them next stages copies into the same bytes.
  const u64 c0 = slot.clusters.offset - mesh_cluster_base_;
  GivenBack given;
  given.clusters = {slot.clusters.offset, slot.clusters.count};
  given.vertices = {mesh_vertex_base_ + c0 * mesh_cluster_vertices_,
                    slot.clusters.count * mesh_cluster_vertices_};
  given.triangles = {mesh_triangle_base_ + c0 * mesh_cluster_triangles_,
                     slot.clusters.count * mesh_cluster_triangles_};
  given.materials = {slot.materials.offset, slot.materials.count};
  drop_pending_copies(pending_geometry_, *this, given);
  give_range(free_mesh_clusters_, slot.clusters);
  texture_bound_retired(static_cast<u32>(slot.materials.offset),
                        static_cast<u32>(slot.materials.count));
  texture_bound_forget(mesh);
  give_range(free_mesh_materials_, slot.materials);
  // Its textures' references back: one nobody else holds leaves the table now and its image once
  // the frames in flight are done (gpu_scene_textures.cpp).
  for (u32 k = 0; k < slot.textures; ++k)
    release_texture(mesh_texture_keys_[mesh_keys_at(slot) + k]);
  slot = MeshSlot{};
}

// ---- a tile's undeclared facts (R378; scene_facts.h)
// ------------------------------------------------------------------------------------------------

void GpuScene::take_undeclared_facts() noexcept {
  undeclared_said_.clear();
  undeclared_facts_ = 0;
  undeclared_count_ = 0;
  facts_record_ = data_ != nullptr ? data_->facts_record : std::string();
  // Only a scene with a mesh room meets a tile's mesh, as only it takes `tile_meshes_specular`: a
  // fact a tile brought in a session before is made now, as a generator's declaration is.
  if (mesh_room_.slots == 0 || data_ == nullptr) return;
  const u32 before = data_->undeclared_facts;
  adopt_facts(before);
  if (before != 0)
    ENGINE_LOG_INFO(log_renderer, "facts a tile brought before, made from the first frame",
                    log::field("facts", static_cast<u64>(before)),
                    log::field("record", std::string_view(facts_record_)));
}

// The four facts a tile's mesh can bring (`admit_mesh`), drawn as the load's own from now on: at
// create for the record's, and by the renderer once the queue's pipelines for them are in (R402).
void GpuScene::adopt_facts(u32 bits) noexcept {
  has_stochastic_materials_ = has_stochastic_materials_ || (bits & k_scene_fact_stochastic) != 0;
  has_projected_materials_ = has_projected_materials_ || (bits & k_scene_fact_projection) != 0;
  has_specular_materials_ = has_specular_materials_ || (bits & k_scene_fact_specular) != 0;
  has_reflective_materials_ = has_reflective_materials_ || (bits & k_scene_fact_reflect) != 0;
}

void GpuScene::note_undeclared_facts(const PlacementMeshData& data, u32 bits) {
  const std::string& name = data.source.path;
  const u64 identity = hash_combine(data.source.source_hash, hash_bytes(name.data(), name.size()));
  for (u32 bit = 0; bit < k_scene_fact_count; ++bit) {
    if ((bits & (1u << bit)) != 0) note_undeclared(identity, 1u << bit);
  }
}

void GpuScene::note_undeclared(u64 mesh_identity, u32 fact) {
  const u64 key = hash_combine(mesh_identity, static_cast<u64>(fact));
  const auto at = std::lower_bound(undeclared_said_.begin(), undeclared_said_.end(), key);
  if (at != undeclared_said_.end() && *at == key) return;
  undeclared_said_.insert(at, key);  // grows only when a new mesh brings a new fact
  ++undeclared_count_;
  undeclared_facts_ |= fact;
  u32 bit = 0;
  while (bit < k_scene_fact_count && fact != (1u << bit))
    ++bit;
  ENGINE_LOG_WARN(
      log_renderer, "a tile's mesh needs a pipeline the scene was not made with",
      log::field("fact", std::string_view(scene_fact_name(bit) != nullptr ? scene_fact_name(bit)
                                                                          : "unknown")),
      log::field("count", static_cast<u64>(undeclared_count_)),
      log::field("record", std::string_view(facts_record_)));
}

void GpuScene::record_undeclared() noexcept {
  if (undeclared_facts_ == 0 || facts_record_.empty()) return;
  const bool recorded = record_undeclared_facts(facts_record_, undeclared_facts_);
  ENGINE_LOG_INFO(log_renderer, "a tile's undeclared facts recorded for the next load",
                  log::field("facts", static_cast<u64>(undeclared_facts_)),
                  log::field("record", std::string_view(facts_record_)),
                  log::field("written", recorded));
  undeclared_facts_ = 0;  // once: a second `destroy` writes nothing
}

}  // namespace engine::renderer

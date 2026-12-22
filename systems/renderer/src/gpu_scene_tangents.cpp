// The author's tangents on the device for the scenes whose merge drops them (roadmap R204;
// docs/subsystems/renderer.md, "An imported asset's own vertex streams").
//
// **They lie in the tail of the attributes buffer.** Every pass that writes geometry after the load
// (the terrain's chunks and the tiles' meshes, a streamed scene's pages) already declares that
// buffer written, and every pass that reads a surface declares it read, so words put there are
// ordered with the vertices they belong to by the barriers the graph has. A buffer of their own
// would be an import and an access in each of those passes, for bytes that arrive in the same copy.
//
// **The mesh room's words are laid out by its arena**, a word for each vertex a cluster may have,
// as its other streams are (gpu_scene_meshes.cpp, "One arena, laid out by clusters"): a list of free
// runs of their own would be a second thing to fragment and a second reason to refuse a mesh, and
// which tile was refused would then depend on the order they arrived in. The price is a word a
// vertex of the arena, whatever its meshes carry, inside `renderer.meshes.budget_mib`.

#include <domain/gfx/device.h>
#include <domain/gfx/tangent_runs.h>
#include <systems/renderer/gpu_scene.h>

#include <cstring>

namespace engine::renderer {

namespace {

constexpr u64 aligned16(u64 v) noexcept { return (v + 15) & ~u64{15}; }

}  // namespace

u64 GpuScene::lay_out_tangents(u64 attribute_bytes) noexcept {
  tangents_ = TangentLayout{};
  tangents_.on = data_->mesh_options.tangents;
  const bool loaded = !data_->tangents.runs.empty();
  const bool room = mesh_room_.slots != 0;
  if (!tangents_.on || (!loaded && !room)) return attribute_bytes;
  const u64 meshes_named = u64{data_->parts.size()} + slot_parts_.size();
  tangents_.runs_at = aligned16(attribute_bytes);
  tangents_.words_at = aligned16(tangents_.runs_at + meshes_named * sizeof(gfx::TangentRun));
  u64 end = tangents_.words_at;
  if (loaded) {
    const u64 words =
        streamed_ ? u64{page_slots_} * slot_vertices_ : u64{data_->tangents.words.size()};
    end = aligned16(end + words * sizeof(u32));
  }
  if (room) {
    tangents_.room_at = end;
    end += u64{mesh_room_.clusters} * mesh_cluster_vertices_ * sizeof(u32);
  }
  return end;
}

bool GpuScene::upload_imported_streams(std::string* error) {
  // An imported asset's tangents, second UV set and colours (G2; gfx.md, "The author's tangent
  // frame"): the one mesh's of a scene read whole, parallel to its vertices, and nothing for a mesh
  // without them. A merge keeps none, and neither does a page.
  const Vector<geometry::VertexExtra>& stream = data_->lod.mesh.extra;
  extra_vertices = streamed_ ? 0u : static_cast<u32>(stream.size());
  const u64 stream_bytes = u64{extra_vertices} * sizeof(geometry::VertexExtra);
  if (!tangents_.on || (extra_vertices == 0 && tangents_.runs_at == 0)) {
    return extra_vertices == 0 || gfx::upload_buffer(*device_, stream.data(), stream_bytes,
                                                     gfx::BufferUsage::Storage, extra, error);
  }
  const u32 run_count = tangents_.runs_at != 0 ? data_->parts.size() + slot_parts_.size() : 0u;
  if (run_count != 0) {
    // The runs, and the load's words, staged for the copies `create` submits once with the rings'
    // first chunks. A streamed scene's words arrive with their pages, a tile's with its admission.
    const u64 run_bytes = u64{run_count} * sizeof(gfx::TangentRun);
    const u64 word_bytes = streamed_ ? 0u : u64{data_->tangents.words.size()} * sizeof(u32);
    gfx::BufferResource staging;
    u64 at = 0;
    if (!stage_bytes(aligned16(run_bytes) + word_bytes, staging, at, error)) return false;
    u8* base = static_cast<u8*>(staging.mapped) + at;
    auto* runs = reinterpret_cast<gfx::TangentRun*>(base);
    for (u32 m = 0; m < run_count; ++m) {
      gfx::TangentRun run;
      if (m < data_->tangents.runs.size() && data_->tangents.runs[m].vertex_count != 0) {
        const SceneTangents::Run& kept = data_->tangents.runs[m];
        run.tangents = attributes.address + tangents_.words_at;
        if (streamed_) {  // a page's clusters index the pool, wherever the page landed
          run.vertex_count = page_slots_ * slot_vertices_;
        } else {
          run.tangents += u64{kept.first_word} * sizeof(u32);
          run.first_vertex = kept.first_vertex;
          run.vertex_count = kept.vertex_count;
        }
      }
      runs[m] = run;
    }
    pending_geometry_.push_back(TerrainUpdate::GeometryCopy{
        staging.buffer, attributes.buffer, gfx::BufferCopy{at, tangents_.runs_at, run_bytes}});
    if (word_bytes != 0) {
      std::memcpy(base + aligned16(run_bytes), data_->tangents.words.data(),
                  static_cast<usize>(word_bytes));
      pending_geometry_.push_back(TerrainUpdate::GeometryCopy{
          staging.buffer, attributes.buffer,
          gfx::BufferCopy{at + aligned16(run_bytes), tangents_.words_at, word_bytes}});
    }
  }
  // The head, then the stream, in one buffer: `imported_streams()` is the address after the head.
  // With the switch on every scene that hands an address has one, since its pipelines step back to
  // read it; one with neither a run nor a stream hands zero, which they test first.
  gfx::TangentRunHead head;
  head.runs = run_count != 0 ? attributes.address + tangents_.runs_at : 0u;
  head.run_count = run_count;
  Vector<u8> bytes(static_cast<u32>(sizeof(head) + stream_bytes));
  std::memcpy(bytes.data(), &head, sizeof(head));
  if (stream_bytes != 0)
    std::memcpy(bytes.data() + sizeof(head), stream.data(), static_cast<usize>(stream_bytes));
  return gfx::upload_buffer(*device_, bytes.data(), bytes.size(), gfx::BufferUsage::Storage, extra,
                            error);
}

u64 GpuScene::imported_streams() const noexcept {
  return tangents_.on && extra.address != 0 ? extra.address + gfx::k_tangent_head_bytes
                                            : extra.address;
}

u64 GpuScene::admitted_tangent_bytes(const PlacementMeshData& data) const noexcept {
  if (tangents_.room_at == 0) return 0;
  return sizeof(gfx::TangentRun) + u64{admitted_tangents(data)} * sizeof(u32);
}

u32 GpuScene::admitted_tangents(const PlacementMeshData& data) const noexcept {
  return data.tangents.size() == data.lod.mesh.vertices.size() ? data.tangents.size() : 0u;
}

// The admission's half: the slot's run and the mesh's words, into the staging the mesh's other
// streams are in and copied by the same frame. The run is written for a mesh that carries none too,
// since the slot may have held one that did.
void GpuScene::stage_admitted_tangents(u32 mesh, u64 first_vertex, const PlacementMeshData& data,
                                       const gfx::BufferResource& staging, u64 at) {
  if (tangents_.room_at == 0) return;
  const u32 count = admitted_tangents(data);
  const u64 words_at = tangents_.room_at + (first_vertex - mesh_vertex_base_) * sizeof(u32);
  gfx::TangentRun run;
  run.tangents = attributes.address + words_at;
  run.first_vertex = static_cast<u32>(first_vertex);
  run.vertex_count = count;
  u8* base = static_cast<u8*>(staging.mapped) + at;
  std::memcpy(base, &run, sizeof(run));
  pending_geometry_.push_back(TerrainUpdate::GeometryCopy{
      staging.buffer, attributes.buffer,
      gfx::BufferCopy{at, tangents_.runs_at + u64{mesh} * sizeof(run), sizeof(run)}});
  if (count == 0) return;
  const u64 bytes = u64{count} * sizeof(u32);
  std::memcpy(base + sizeof(run), data.tangents.data(), static_cast<usize>(bytes));
  pending_geometry_.push_back(TerrainUpdate::GeometryCopy{
      staging.buffer, attributes.buffer, gfx::BufferCopy{at + sizeof(run), words_at, bytes}});
}

}  // namespace engine::renderer

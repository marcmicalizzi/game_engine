// The mesh room's arena compacts (R222; docs/subsystems/renderer.md, "The arena compacts"): a run
// of free clusters made for a mesh the room's free total would hold, by sliding a bounded number
// of resident clusters together between two frames.
//
// **Every reader of a mesh's range follows, and this is the list.** What a frame reads of a mesh's
// place is its `gfx::MeshDesc` (written again by the frame's record upload), the offsets baked into
// its `ClusterDesc`s (patched here and staged), the scene's pair table, whose entries hold scene
// cluster indices (the mesh's instances are marked in every table set, and the set a frame flips to
// has their pairs expanded again from the record just written), and the streams themselves. All of
// it lands in the one frame that copies the streams, and the frames in flight before it read the
// old records, the old set and the old bytes: that frame's first copy waits for them. A visibility
// id is `pair << 8 | triangle` with the pair a cluster *of its mesh*, so no id, no tie and nothing
// kept by pair knows a mesh moved. What is keyed by scene cluster and kept across frames is the
// load's alone (the shadow proxy's coverage, the micromaps, the resident cluster cache, the static
// structures); a table that ever keys the room's clusters has to be told here.
//
// **Where the work is.** The plan, the patched descriptors and the marking are the committing
// thread's, between frames, into lists given their room at the load; the copies are the device's,
// two passes of the next frame. Off (`renderer.meshes.compact_clusters` 0, the default) no mover is
// made, the arena is what it was, and `make_mesh_run` counts why the room refused and says none.

#include "mesh_mover.h"

#include <core/log/log.h>
#include <core/profiling/startup_trace.h>  // stages only: timing, never logic
#include <domain/geometry/cluster_lod.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <renderer_log.h>
#include <utility>

namespace engine::renderer {

namespace {

tunables::Int meshes_compact_clusters{
    "renderer.meshes.compact_clusters", 0, 0, 65'536,
    "Clusters of resident meshes the room may move between two frames to make a run for a mesh its "
    "free total would hold, at most (an eighth of the arena at most). What a move copies through "
    "comes out of renderer.meshes.budget_mib. 0: the room never moves a mesh"};

}  // namespace

void MeshMover::Batch::clear() noexcept {
  for (u32 s = 0; s < k_streams; ++s) {
    gather[s].clear();
    scatter[s].clear();
  }
  clusters.clear();
}

void MeshMover::Batch::reserve() {
  for (u32 s = 0; s < k_streams; ++s) {
    gather[s].reserve(k_moves);
    scatter[s].reserve(k_moves);
  }
  clusters.reserve(k_moves);
}

void GpuScene::MeshMoverDelete::operator()(MeshMover* mover) const noexcept {
  delete mover;  // engine-lint: allow-raw-new the unique_ptr's deleter
}

bool GpuScene::mesh_moves_handed() const noexcept {
  return mesh_mover_ != nullptr && !mesh_mover_->handed.empty();
}

gfx::BufferUsage GpuScene::mesh_move_source() const noexcept {
  return mesh_mover_ != nullptr ? gfx::BufferUsage::TransferSrc : gfx::BufferUsage::None;
}

// The mover, when the switch asks for one, for an arena of about `arena` clusters: how many
// clusters a plan may move, for which the room's layout takes the scratch out of its budget.
u32 GpuScene::plan_mesh_mover(u64 arena) {
  mesh_mover_.reset();
  mesh_moves_ = MeshMoveStats{};
  const u64 asked = static_cast<u64>(meshes_compact_clusters.get());
  const u32 bound = static_cast<u32>(std::min<u64>(asked, arena / 8));
  if (bound == 0) return 0;
  auto made = std::make_unique<MeshMover>();
  made->bound = bound;
  mesh_mover_.reset(made.release());
  return bound;
}

// The rest of it, once the scene's buffers exist: the scratch and the lists' room.
bool GpuScene::create_mesh_mover(std::string* error) {
  MeshMover& m = *mesh_mover_;
  const u64 first = mesh_cluster_base_;
  const auto add = [&](const gfx::BufferResource& buffer, u64 base, u64 stride) {
    if (!buffer.buffer.valid()) return;
    const u64 at = m.stream_count == 0 ? 0
                                       : m.streams[m.stream_count - 1].scratch +
                                             u64{m.bound} * m.streams[m.stream_count - 1].stride;
    m.streams[m.stream_count++] = MeshMover::Stream{buffer.buffer, base, stride, at};
  };
  m.stream_count = 0;
  m.clusters = clusters.buffer;
  add(lods, first * sizeof(geometry::ClusterLodDesc), sizeof(geometry::ClusterLodDesc));
  add(quantized, mesh_vertex_base_ * 6, u64{mesh_cluster_vertices_} * 6);
  add(attributes, mesh_vertex_base_ * sizeof(geometry::VertexAttributes),
      u64{mesh_cluster_vertices_} * sizeof(geometry::VertexAttributes));
  add(triangles, mesh_triangle_base_ * sizeof(u32), u64{mesh_cluster_triangles_} * sizeof(u32));
  add(cluster_materials, first * sizeof(u32), sizeof(u32));
  if (ray_tracing_) {
    add(vertices, mesh_vertex_base_ * sizeof(Vec3), u64{mesh_cluster_vertices_} * sizeof(Vec3));
    add(indices8, mesh_triangle_base_ * 3, u64{mesh_cluster_triangles_} * 3);
  }
  const MeshMover::Stream& last = m.streams[m.stream_count - 1];
  const u64 bytes = last.scratch + u64{m.bound} * last.stride;
  if (!gfx::create_buffer(*device_, bytes,
                          gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst, false,
                          m.scratch, error)) {
    return false;
  }
  m.descs.resize(mesh_room_.clusters);
  m.moved.assign(mesh_room_.slots, u8{0});
  m.written.reserve(MeshMover::k_written);
  m.residents.reserve(mesh_room_.slots);
  m.moves.reserve(MeshMover::k_moves);
  m.pending.reserve();
  m.handed.reserve();
  // A record a moved mesh, beside the two a slot the room reserved for (`lay_out_mesh_slots`).
  pending_mesh_writes_.reserve(pending_mesh_writes_.capacity() + MeshMover::k_moves);
  ENGINE_LOG_INFO(log_renderer, "mesh room compacts", log::field("clusters_a_move", m.bound),
                  log::field("scratch_bytes", bytes),
                  log::field("host_bytes", u64{m.descs.size()} * sizeof(geometry::ClusterDesc)));
  return true;
}

void GpuScene::destroy_mesh_mover() noexcept {
  const MeshMoveStats& s = mesh_moves_;
  if (s.refused_clusters + s.refused_run + s.refused_materials + s.refused_material_run != 0) {
    ENGINE_LOG_INFO(log_renderer, "mesh room's refusals over the run",
                    log::field("clusters", s.refused_clusters),
                    log::field("run_of_clusters", s.refused_run),
                    log::field("materials", s.refused_materials),
                    log::field("run_of_materials", s.refused_material_run),
                    log::field("plans", s.plans), log::field("meshes_moved", s.meshes),
                    log::field("clusters_moved", s.clusters), log::field("waited", s.waited));
  }
  mesh_moves_ = MeshMoveStats{};  // once: a second `destroy` says nothing
  if (mesh_mover_ == nullptr) return;
  gfx::destroy_buffer(*device_, mesh_mover_->scratch);
  mesh_mover_.reset();
}

// Slots just written into the instance table (`write_slots`): the meshes they name now.
void GpuScene::note_slot_meshes(u32 begin, u32 count) {
  Vector<u32>& names = mesh_mover_->slot_mesh;
  if (names.capacity() < instance_table_.size()) names.reserve(instance_table_.capacity());
  if (names.size() < instance_table_.size()) names.resize(instance_table_.size(), ~0u);
  for (u32 slot = begin; slot < begin + count; ++slot)
    names[slot] = instance_table_[slot].mesh;
}

// A mesh just admitted: its descriptors kept, and its run named as written by a copy the next frame
// records, which no plan before that frame may read from or write over.
void GpuScene::note_mesh_written(const Range& run, const geometry::ClusterDesc* staged) noexcept {
  MeshMover& m = *mesh_mover_;
  std::memcpy(m.descs.data() + (run.offset - mesh_cluster_base_), staged,
              static_cast<usize>(run.count * sizeof(geometry::ClusterDesc)));
  if (m.written.size() == m.written.capacity()) {
    m.written_lost = true;
    return;
  }
  m.written.push_back(ClusterRun{run.offset, run.count});
}

// With the copies staged since the last frame (`terrain_prepare`): the plan is this frame's, and
// the runs written are recorded by it.
void GpuScene::hand_over_mesh_moves() noexcept {
  MeshMover& m = *mesh_mover_;
  std::swap(m.handed, m.pending);
  m.pending.clear();
  m.written.clear();
  m.written_lost = false;
}

MeshRun GpuScene::make_mesh_run(u32 cluster_count, u32 material_count, u64 reserved_clusters,
                                u64 reserved_materials) {
  if (mesh_room_.slots == 0 || cluster_count == 0 || cluster_count > mesh_room_.max_clusters)
    return MeshRun::none;
  // Why the room refused it, in `mesh_fits`' order.
  if (u64{cluster_count} + reserved_clusters + mesh_use_.clusters > mesh_room_.clusters) {
    ++mesh_moves_.refused_clusters;
    return MeshRun::none;
  }
  if (u64{material_count} + reserved_materials + mesh_use_.materials > mesh_room_.materials) {
    ++mesh_moves_.refused_materials;
    return MeshRun::none;
  }
  const auto holds = [](const Vector<Range>& free, u64 count) {
    for (const Range& run : free)
      if (run.count >= count) return true;
    return false;
  };
  const bool run = holds(free_mesh_clusters_, cluster_count);
  if (!holds(free_mesh_materials_, material_count)) {
    // Counted for the clusters' run first, as the room asks: a mesh short of both is that.
    ++(run ? mesh_moves_.refused_material_run : mesh_moves_.refused_run);
    return MeshRun::none;
  }
  if (run) return MeshRun::none;  // refused for something else: a slot of the table, a texture
  ++mesh_moves_.refused_run;
  if (mesh_mover_ == nullptr) return MeshRun::none;
  return move_meshes(cluster_count);
}

MeshRun GpuScene::move_meshes(u32 wanted) {
  MeshMover& m = *mesh_mover_;
  // One plan between two frames: a second would read what the first has not copied yet.
  if (!m.pending.empty() || m.written_lost) {
    ++mesh_moves_.waited;
    return MeshRun::moving;
  }
  ENGINE_STARTUP_STAGE("mesh room compacts");
  m.residents.clear();
  for (u32 s = 0; s < mesh_slots_.size(); ++s) {
    const MeshSlot& slot = mesh_slots_[s];
    if (slot.loaded) m.residents.push_back(MeshPlace{s, slot.clusters.offset, slot.clusters.count});
  }
  std::sort(m.residents.begin(), m.residents.end(),
            [](const MeshPlace& a, const MeshPlace& b) { return a.first < b.first; });
  const MeshRun answer =
      plan_mesh_moves(ClusterRun{mesh_cluster_base_, mesh_room_.clusters},
                      std::span<const MeshPlace>(m.residents.data(), m.residents.size()),
                      std::span<const ClusterRun>(m.written.data(), m.written.size()), wanted,
                      m.bound, m.moves);
  u64 total = 0;
  for (const MeshMove& move : m.moves)
    total += move.count;
  if (total == 0) {
    // No window: it may be the runs waiting for the next frame's copies that broke one.
    if (answer != MeshRun::none || m.written.empty()) return answer;
    ++mesh_moves_.waited;
    return MeshRun::moving;
  }
  u64 at = 0;
  if (!ring_take(total * sizeof(geometry::ClusterDesc), at)) {
    ++mesh_moves_.waited;  // the frames in flight still hold the staging ring
    return MeshRun::moving;
  }
  m.pending.staging = staging_ring_.buffer;
  u8* staged = static_cast<u8*>(staging_ring_.mapped) + at;
  u64 packed = 0;  // clusters before this mesh's in the scratch and in the staging
  for (const MeshMove& move : m.moves) {
    const u64 from = move.from - mesh_cluster_base_;
    const u64 to = move.to - mesh_cluster_base_;
    const u32 mesh = mesh_room_.first_mesh + move.slot;
    mesh_slots_[move.slot].clusters.offset = move.to;
    geometry::ClusterMeshPart& part = slot_parts_[mesh_part_base_ + move.slot];
    part.first_cluster = static_cast<u32>(move.to);
    part.first_vertex = static_cast<u32>(mesh_vertex_base_ + to * mesh_cluster_vertices_);
    mesh_descs_[mesh].first_cluster = static_cast<u32>(move.to);
    pending_mesh_writes_.push_back(mesh);
    m.moved[move.slot] = 1;
    // Its descriptors, their offsets moved with it. Downwards and in the arena's order, so a
    // record is read before anything is written over it.
    const u32 back_vertices = static_cast<u32>((from - to) * mesh_cluster_vertices_);
    const u32 back_triangles = static_cast<u32>((from - to) * mesh_cluster_triangles_);
    geometry::ClusterDesc* descs = m.descs.data();
    for (u64 c = 0; c < move.count; ++c) {
      geometry::ClusterDesc desc = descs[from + c];
      desc.vertex_offset -= back_vertices;
      desc.triangle_offset -= back_triangles;
      descs[to + c] = desc;
    }
    std::memcpy(staged + packed * sizeof(geometry::ClusterDesc), descs + to,
                static_cast<usize>(move.count * sizeof(geometry::ClusterDesc)));
    m.pending.clusters.push_back(gfx::BufferCopy{at + packed * sizeof(geometry::ClusterDesc),
                                                 move.to * sizeof(geometry::ClusterDesc),
                                                 move.count * sizeof(geometry::ClusterDesc)});
    for (u32 s = 0; s < m.stream_count; ++s) {
      const MeshMover::Stream& stream = m.streams[s];
      const u64 through = stream.scratch + packed * stream.stride;
      const u64 bytes = move.count * stream.stride;
      m.pending.gather[s].push_back(
          gfx::BufferCopy{stream.base + from * stream.stride, through, bytes});
      m.pending.scatter[s].push_back(
          gfx::BufferCopy{through, stream.base + to * stream.stride, bytes});
    }
    packed += move.count;
  }
  // The free runs are what lies between the residents where they stand now: at most one more than
  // the meshes, which the list has room for.
  free_mesh_clusters_.clear();
  u64 end = mesh_cluster_base_;
  for (const MeshPlace& place : m.residents) {
    const Range& run = mesh_slots_[place.slot].clusters;
    if (run.offset > end) free_mesh_clusters_.push_back(Range{end, run.offset - end});
    end = run.offset + run.count;
  }
  const u64 arena_end = u64{mesh_cluster_base_} + mesh_room_.clusters;
  if (arena_end > end) free_mesh_clusters_.push_back(Range{end, arena_end - end});
  // The pairs of every instance of a moved mesh hold its clusters' scene indices: written again in
  // each table set, when a frame flips to it.
  const u32 slots = std::min<u32>(m.slot_mesh.size(), instance_table_.size());
  for (u32 slot = static_instances_; slot < slots; ++slot) {
    const u32 of_room = m.slot_mesh[slot] - mesh_room_.first_mesh;  // wraps past every slot below
    if (of_room < mesh_room_.slots && m.moved[of_room] != 0) mark_instance_written(slot);
  }
  for (const MeshMove& move : m.moves)
    m.moved[move.slot] = 0;
  ++mesh_moves_.plans;
  mesh_moves_.meshes += m.moves.size();
  mesh_moves_.clusters += total;
  mesh_use_.staged_bytes += total * sizeof(geometry::ClusterDesc);
  return answer;
}

// **Two passes, through a scratch.** A mesh slid by less than its own length overlaps where it was,
// and regions of one copy may not overlap, nor may two of one pass read what the other writes: so
// every stream is copied out whole, and then back. The gather declares the streams it reads as
// written: the last frame's upload is behind a barrier that named that frame's readers, and a
// declared write is ordered after everything before it and sees it, where a read of a buffer last
// read is given no barrier at all.
void add_mesh_move_passes(gfx::RenderGraph& graph, const GpuScene& scene,
                          std::span<const gfx::RgBuffer> streams) {
  if (!scene.mesh_moves_handed()) return;
  const MeshMover* const mover = scene.mesh_mover();
  const gfx::RgBuffer scratch =
      graph.import_buffer("mesh move scratch", mover->scratch, gfx::PipelineStage::AllCommands,
                          gfx::MemoryAccess::MemoryRead);
  graph.add_pass(
      "mesh gather", gfx::PassKind::Transfer,
      [streams, scratch](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer handle : streams)
          if (handle.valid()) b.write(handle, gfx::Access::TransferWrite);
        b.write(scratch, gfx::Access::TransferWrite);
      },
      [mover](gfx::CommandList cb, gfx::RenderGraph&) {
        for (u32 s = 0; s < mover->stream_count; ++s) {
          const Vector<gfx::BufferCopy>& copies = mover->handed.gather[s];
          cb.copy_buffer(mover->streams[s].buffer, mover->scratch.buffer,
                         std::span<const gfx::BufferCopy>(copies.data(), copies.size()));
        }
      });
  graph.add_pass(
      "mesh scatter", gfx::PassKind::Transfer,
      [streams, scratch](gfx::PassBuilder& b) {
        b.read(scratch, gfx::Access::TransferRead);
        for (const gfx::RgBuffer handle : streams)
          if (handle.valid()) b.write(handle, gfx::Access::TransferWrite);
      },
      [mover](gfx::CommandList cb, gfx::RenderGraph&) {
        const MeshMover::Batch& batch = mover->handed;
        for (u32 s = 0; s < mover->stream_count; ++s) {
          cb.copy_buffer(mover->scratch.buffer, mover->streams[s].buffer,
                         std::span<const gfx::BufferCopy>(batch.scatter[s].data(),
                                                          batch.scatter[s].size()));
        }
        cb.copy_buffer(batch.staging, mover->clusters,
                       std::span<const gfx::BufferCopy>(batch.clusters.data(),
                                                        batch.clusters.size()));
      });
}

}  // namespace engine::renderer

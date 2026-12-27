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
// structures); a table that ever keys the room's clusters has to be told here (`slide`).
//
// **Where the work is.** The plan, the patched descriptors and the marking are the committing
// thread's, between frames, into lists given their room at the load; the copies are the device's,
// two passes of the next frame. Off (`renderer.meshes.compact_clusters` 0, the default) no mover is
// made, the arena is what it was, and `make_run` counts why the room refused and says none.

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

void MeshMoverDelete::operator()(MeshMover* mover) const noexcept {
  delete mover;  // engine-lint: allow-raw-new the unique_ptr's deleter
}

bool MeshMover::handed_over(const GpuScene& scene) noexcept {
  return scene.mesh_mover_ != nullptr && !scene.mesh_mover_->handed.empty();
}

gfx::BufferUsage MeshMover::source(const GpuScene& scene) noexcept {
  return scene.mesh_mover_ != nullptr ? gfx::BufferUsage::TransferSrc : gfx::BufferUsage::None;
}

u32 MeshMover::make(GpuScene& scene, u64 arena) {
  scene.mesh_mover_.reset();
  scene.mesh_moves_ = MeshMoveStats{};
  const u64 asked = static_cast<u64>(meshes_compact_clusters.get());
  const u32 most = static_cast<u32>(std::min<u64>(asked, arena / 8));
  if (most == 0) return 0;
  auto made = std::make_unique<MeshMover>();
  made->bound = most;
  scene.mesh_mover_.reset(made.release());
  return most;
}

bool MeshMover::create(GpuScene& scene, std::string* error) {
  if (scene.mesh_mover_ == nullptr) return true;
  MeshMover& m = *scene.mesh_mover_;
  const u64 first = scene.mesh_cluster_base_;
  const u64 vertex = scene.mesh_vertex_base_;
  const u64 triangle = scene.mesh_triangle_base_;
  const u64 cluster_vertices = scene.mesh_cluster_vertices_;
  const u64 cluster_triangles = scene.mesh_cluster_triangles_;
  const auto add = [&m](const gfx::BufferResource& buffer, u64 base, u64 stride) {
    if (!buffer.buffer.valid()) return;
    const u64 at = m.stream_count == 0 ? 0
                                       : m.streams[m.stream_count - 1].scratch +
                                             u64{m.bound} * m.streams[m.stream_count - 1].stride;
    m.streams[m.stream_count++] = Stream{buffer.buffer, base, stride, at};
  };
  m.stream_count = 0;
  m.clusters = scene.clusters.buffer;
  add(scene.lods, first * sizeof(geometry::ClusterLodDesc), sizeof(geometry::ClusterLodDesc));
  add(scene.quantized, vertex * 6, cluster_vertices * 6);
  add(scene.attributes, vertex * sizeof(geometry::VertexAttributes),
      cluster_vertices * sizeof(geometry::VertexAttributes));
  add(scene.triangles, triangle * sizeof(u32), cluster_triangles * sizeof(u32));
  add(scene.cluster_materials, first * sizeof(u32), sizeof(u32));
  if (scene.ray_tracing_) {
    add(scene.vertices, vertex * sizeof(Vec3), cluster_vertices * sizeof(Vec3));
    add(scene.indices8, triangle * 3, cluster_triangles * 3);
  }
  const Stream& last = m.streams[m.stream_count - 1];
  const u64 bytes = last.scratch + u64{m.bound} * last.stride;
  if (!gfx::create_buffer(*scene.device_, bytes,
                          gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst, false,
                          m.scratch, error)) {
    return false;
  }
  m.descs.resize(scene.mesh_room_.clusters);
  m.moved.assign(scene.mesh_room_.slots, u8{0});
  m.written.reserve(k_written);
  m.residents.reserve(scene.mesh_room_.slots);
  m.moves.reserve(k_moves);
  m.pending.reserve();
  m.handed.reserve();
  // A record a moved mesh, beside the two a slot the room reserved for (`lay_out_mesh_slots`).
  scene.pending_mesh_writes_.reserve(scene.pending_mesh_writes_.capacity() + k_moves);
  ENGINE_LOG_INFO(log_renderer, "mesh room compacts", log::field("clusters_a_move", m.bound),
                  log::field("scratch_bytes", bytes),
                  log::field("host_bytes", u64{m.descs.size()} * sizeof(geometry::ClusterDesc)));
  return true;
}

void MeshMover::destroy(GpuScene& scene) noexcept {
  const MeshMoveStats& s = scene.mesh_moves_;
  if (s.refused_clusters + s.refused_run + s.refused_materials + s.refused_material_run != 0) {
    ENGINE_LOG_INFO(log_renderer, "mesh room's refusals over the run",
                    log::field("clusters", s.refused_clusters),
                    log::field("run_of_clusters", s.refused_run),
                    log::field("materials", s.refused_materials),
                    log::field("run_of_materials", s.refused_material_run),
                    log::field("plans", s.plans), log::field("meshes_moved", s.meshes),
                    log::field("clusters_moved", s.clusters),
                    log::field("instances_rewritten", s.instances), log::field("waited", s.waited));
  }
  scene.mesh_moves_ = MeshMoveStats{};  // once: a second `destroy` says nothing
  if (scene.mesh_mover_ == nullptr) return;
  gfx::destroy_buffer(*scene.device_, scene.mesh_mover_->scratch);
  scene.mesh_mover_.reset();
}

void MeshMover::note_slots(GpuScene& scene, u32 begin, u32 count) {
  Vector<u32>& names = scene.mesh_mover_->slot_mesh;
  const Vector<gfx::InstanceDesc>& table = scene.instance_table_;
  if (names.capacity() < table.size()) names.reserve(table.capacity());
  if (names.size() < table.size()) names.resize(table.size(), ~0u);
  for (u32 slot = begin; slot < begin + count; ++slot)
    names[slot] = table[slot].mesh;
}

void MeshMover::note_admitted(GpuScene& scene, u64 first, u64 count,
                              const geometry::ClusterDesc* staged) noexcept {
  MeshMover& m = *scene.mesh_mover_;
  std::memcpy(m.descs.data() + (first - scene.mesh_cluster_base_), staged,
              static_cast<usize>(count * sizeof(geometry::ClusterDesc)));
  if (m.written.size() == m.written.capacity()) {
    m.written_lost = true;
    return;
  }
  m.written.push_back(ClusterRun{first, count});
}

void MeshMover::hand_over(GpuScene& scene) noexcept {
  MeshMover& m = *scene.mesh_mover_;
  std::swap(m.handed, m.pending);
  m.pending.clear();
  m.written.clear();
  m.written_lost = false;
}

MeshRun MeshMover::make_run(GpuScene& scene, u32 cluster_count, u32 material_count,
                            u64 reserved_clusters, u64 reserved_materials) {
  const GpuScene::MeshRoom& room = scene.mesh_room_;
  const GpuScene::MeshUse& use = scene.mesh_use_;
  MeshMoveStats& stats = scene.mesh_moves_;
  if (room.slots == 0 || cluster_count == 0 || cluster_count > room.max_clusters)
    return MeshRun::none;
  // Why the room refused it, in `GpuScene::mesh_fits`' order.
  if (u64{cluster_count} + reserved_clusters + use.clusters > room.clusters) {
    ++stats.refused_clusters;
    return MeshRun::none;
  }
  if (u64{material_count} + reserved_materials + use.materials > room.materials) {
    ++stats.refused_materials;
    return MeshRun::none;
  }
  const auto holds = [](const auto& free_runs, u64 count) {
    for (const auto& free_run : free_runs)
      if (free_run.count >= count) return true;
    return false;
  };
  const bool run = holds(scene.free_mesh_clusters_, cluster_count);
  if (!holds(scene.free_mesh_materials_, material_count)) {
    // Counted for the clusters' run first, as the room asks: a mesh short of both is that.
    ++(run ? stats.refused_material_run : stats.refused_run);
    return MeshRun::none;
  }
  if (run) return MeshRun::none;  // refused for something else: a slot of the table, a texture
  ++stats.refused_run;
  if (scene.mesh_mover_ == nullptr) return MeshRun::none;
  return slide(scene, cluster_count);
}

MeshRun MeshMover::slide(GpuScene& scene, u32 wanted) {
  MeshMover& m = *scene.mesh_mover_;
  const GpuScene::MeshRoom& room = scene.mesh_room_;
  MeshMoveStats& stats = scene.mesh_moves_;
  const u64 arena_first = scene.mesh_cluster_base_;
  // One plan between two frames: a second would read what the first has not copied yet.
  if (!m.pending.empty() || m.written_lost) {
    ++stats.waited;
    return MeshRun::moving;
  }
  ENGINE_STARTUP_STAGE("mesh room compacts");
  m.residents.clear();
  for (u32 s = 0; s < scene.mesh_slots_.size(); ++s) {
    const GpuScene::MeshSlot& slot = scene.mesh_slots_[s];
    if (slot.loaded) m.residents.push_back(MeshPlace{s, slot.clusters.offset, slot.clusters.count});
  }
  std::sort(m.residents.begin(), m.residents.end(),
            [](const MeshPlace& a, const MeshPlace& b) { return a.first < b.first; });
  const MeshRun answer =
      plan_mesh_moves(ClusterRun{arena_first, room.clusters},
                      std::span<const MeshPlace>(m.residents.data(), m.residents.size()),
                      std::span<const ClusterRun>(m.written.data(), m.written.size()), wanted,
                      m.bound, m.moves);
  u64 total = 0;
  for (const MeshMove& move : m.moves)
    total += move.count;
  if (total == 0) {
    // No window: it may be the runs waiting for the next frame's copies that broke one.
    if (answer != MeshRun::none || m.written.empty()) return answer;
    ++stats.waited;
    return MeshRun::moving;
  }
  u64 at = 0;
  if (!scene.ring_take(total * sizeof(geometry::ClusterDesc), at)) {
    ++stats.waited;  // the frames in flight still hold the staging ring
    return MeshRun::moving;
  }
  m.pending.staging = scene.staging_ring_.buffer;
  u8* staged = static_cast<u8*>(scene.staging_ring_.mapped) + at;
  u64 packed = 0;  // clusters before this mesh's in the scratch and in the staging
  for (const MeshMove& move : m.moves) {
    const u64 from = move.from - arena_first;
    const u64 to = move.to - arena_first;
    const u32 mesh = room.first_mesh + move.slot;
    scene.mesh_slots_[move.slot].clusters.offset = move.to;
    geometry::ClusterMeshPart& part = scene.slot_parts_[scene.mesh_part_base_ + move.slot];
    part.first_cluster = static_cast<u32>(move.to);
    part.first_vertex =
        static_cast<u32>(scene.mesh_vertex_base_ + to * scene.mesh_cluster_vertices_);
    scene.mesh_descs_[mesh].first_cluster = static_cast<u32>(move.to);
    scene.pending_mesh_writes_.push_back(mesh);
    m.moved[move.slot] = 1;
    // Its descriptors, their offsets moved with it. Downwards and in the arena's order, so a
    // record is read before anything is written over it.
    const u32 back_vertices = static_cast<u32>((from - to) * scene.mesh_cluster_vertices_);
    const u32 back_triangles = static_cast<u32>((from - to) * scene.mesh_cluster_triangles_);
    geometry::ClusterDesc* records = m.descs.data();
    for (u64 c = 0; c < move.count; ++c) {
      geometry::ClusterDesc desc = records[from + c];
      desc.vertex_offset -= back_vertices;
      desc.triangle_offset -= back_triangles;
      records[to + c] = desc;
    }
    std::memcpy(staged + packed * sizeof(geometry::ClusterDesc), records + to,
                static_cast<usize>(move.count * sizeof(geometry::ClusterDesc)));
    m.pending.clusters.push_back(gfx::BufferCopy{at + packed * sizeof(geometry::ClusterDesc),
                                                 move.to * sizeof(geometry::ClusterDesc),
                                                 move.count * sizeof(geometry::ClusterDesc)});
    for (u32 s = 0; s < m.stream_count; ++s) {
      const Stream& stream = m.streams[s];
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
  scene.free_mesh_clusters_.clear();
  u64 end = arena_first;
  for (const MeshPlace& place : m.residents) {
    const GpuScene::Range& run = scene.mesh_slots_[place.slot].clusters;
    if (run.offset > end)
      scene.free_mesh_clusters_.push_back(GpuScene::Range{end, run.offset - end});
    end = run.offset + run.count;
  }
  const u64 arena_end = arena_first + room.clusters;
  if (arena_end > end) scene.free_mesh_clusters_.push_back(GpuScene::Range{end, arena_end - end});
  // The pairs of every instance of a moved mesh hold its clusters' scene indices: written again in
  // each table set, when a frame flips to it. **Not bounded by the tunable**, which counts
  // clusters: a mesh many instances name costs them all, so they are counted.
  const u32 named = std::min<u32>(m.slot_mesh.size(), scene.instance_table_.size());
  for (u32 slot = scene.static_instances_; slot < named; ++slot) {
    const u32 of_room = m.slot_mesh[slot] - room.first_mesh;  // wraps past every slot below
    if (of_room >= room.slots || m.moved[of_room] == 0) continue;
    scene.mark_instance_written(slot);
    ++stats.instances;
  }
  for (const MeshMove& move : m.moves)
    m.moved[move.slot] = 0;
  ++stats.plans;
  stats.meshes += m.moves.size();
  stats.clusters += total;
  scene.mesh_use_.staged_bytes += total * sizeof(geometry::ClusterDesc);
  return answer;
}

// **Two passes, through a scratch.** A mesh slid by less than its own length overlaps where it was,
// and regions of one copy may not overlap, nor may two of one pass read what the other writes: so
// every stream is copied out whole, and then back.
//
// **The gather declares each stream read and then written, the write last** (gfx.md, "Render graph
// v0"). The read is what it does, and orders the copy behind a pass of this frame that wrote the
// stream (the live bodies' fit, the LOD records). The write it does not do: the streams are
// imported as last read everywhere, a read behind reads is given no barrier, and a write is given
// one, which holds the copy behind the frames in flight and names the transfer read beside the
// write, so the copy sees what an earlier frame uploaded. It is last because a pass leaves a buffer
// in the state of its last declared use, and a pass behind one left as read may get no barrier.
//
// Their zones carry the terrain upload's name, which the timer sums, so what a move costs the
// device is in the time an admission's copies already report.
void add_mesh_move_passes(gfx::RenderGraph& graph, const GpuScene& scene, gfx::GpuTimer& timer,
                          std::span<const gfx::RgBuffer> streams) {
  if (!MeshMover::handed_over(scene)) return;
  const MeshMover* const mover = scene.mesh_mover();
  const gfx::RgBuffer scratch =
      graph.import_buffer("mesh move scratch", mover->scratch, gfx::PipelineStage::AllCommands,
                          gfx::MemoryAccess::MemoryRead);
  graph.add_pass(
      "mesh gather", gfx::PassKind::Transfer,
      [streams, scratch](gfx::PassBuilder& b) {
        for (const gfx::RgBuffer handle : streams) {
          if (!handle.valid()) continue;
          b.read(handle, gfx::Access::TransferRead);
          b.write(handle, gfx::Access::TransferWrite);  // last: see above
        }
        b.write(scratch, gfx::Access::TransferWrite);
      },
      [mover, &timer](gfx::CommandList cb, gfx::RenderGraph&) {
        timer.begin(cb, "terrain upload");
        for (u32 s = 0; s < mover->stream_count; ++s) {
          const Vector<gfx::BufferCopy>& copies = mover->handed.gather[s];
          cb.copy_buffer(mover->streams[s].buffer, mover->scratch.buffer,
                         std::span<const gfx::BufferCopy>(copies.data(), copies.size()));
        }
        timer.end(cb);
      });
  graph.add_pass(
      "mesh scatter", gfx::PassKind::Transfer,
      [streams, scratch](gfx::PassBuilder& b) {
        b.read(scratch, gfx::Access::TransferRead);
        for (const gfx::RgBuffer handle : streams)
          if (handle.valid()) b.write(handle, gfx::Access::TransferWrite);
      },
      [mover, &timer](gfx::CommandList cb, gfx::RenderGraph&) {
        timer.begin(cb, "terrain upload");
        const MeshMover::Batch& batch = mover->handed;
        for (u32 s = 0; s < mover->stream_count; ++s) {
          cb.copy_buffer(mover->scratch.buffer, mover->streams[s].buffer,
                         std::span<const gfx::BufferCopy>(batch.scatter[s].data(),
                                                          batch.scatter[s].size()));
        }
        cb.copy_buffer(batch.staging, mover->clusters,
                       std::span<const gfx::BufferCopy>(batch.clusters.data(),
                                                        batch.clusters.size()));
        timer.end(cb);
      });
}

}  // namespace engine::renderer

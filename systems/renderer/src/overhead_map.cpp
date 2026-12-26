#include <core/hash/hash.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/overhead_map.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

namespace engine::renderer {

namespace {

constexpr i64 k_block_cells = static_cast<i64>(gfx::k_overhead_block_cells);
constexpr f64 k_block_m =
    static_cast<f64>(gfx::k_overhead_cell_m) * static_cast<f64>(gfx::k_overhead_block_cells);
constexpr i32 k_sub_side = static_cast<i32>(gfx::k_overhead_block_cells * gfx::k_overhead_sub);
constexpr f32 k_sub_per_m = static_cast<f32>(gfx::k_overhead_sub) / gfx::k_overhead_cell_m;
constexpr i64 k_steps_per_world_cell = 64 * 32;  // k_world_cell_m * k_overhead_steps
constexpr i32 k_no_height = std::numeric_limits<i32>::min();
// An instance over more blocks than this is asked for by every block instead (a long building, a
// far forest's tile): its box turns most of them away.
constexpr i64 k_wide_blocks = 64;

// What a fill reads of a record is its first 64 bytes: where it stands and which mesh it draws.
constexpr usize k_placed_bytes = 64;
static_assert(offsetof(gfx::InstanceDesc, material_base) == k_placed_bytes);

u64 block_key(i64 x, i64 z) noexcept {
  return static_cast<u64>(static_cast<u32>(x)) << 32 | static_cast<u64>(static_cast<u32>(z));
}
u32 wrapped_block(i64 v) noexcept {
  return static_cast<u32>(v & static_cast<i64>(gfx::k_overhead_blocks - 1));
}
i64 block_of(f64 metres) noexcept { return static_cast<i64>(std::floor(metres / k_block_m)); }

struct Span2 {
  f64 lo = 0.0;
  f64 hi = 0.0;
};

// The world's extent of an instance along one axis, from its mesh's box.
Span2 instance_span(const gfx::InstanceDesc& instance, const OverheadSource::Mesh& mesh,
                    u32 axis) noexcept {
  const Vec4& r = instance.rows[axis];
  const Vec3 mid = (mesh.lo + mesh.hi) * 0.5f;
  const Vec3 half = (mesh.hi - mesh.lo) * 0.5f;
  const i32 cell = axis == 0 ? instance.cell.x : axis == 1 ? instance.cell.y : instance.cell.z;
  const f64 at = static_cast<f64>(cell) * k_world_cell_m +
                 static_cast<f64>(r.x * mid.x + r.y * mid.y + r.z * mid.z + r.w);
  const f64 reach = static_cast<f64>(std::fabs(r.x) * half.x + std::fabs(r.y) * half.y +
                                     std::fabs(r.z) * half.z);
  return Span2{at - reach, at + reach};
}

}  // namespace

u64 OverheadSource::bytes() const noexcept {
  return u64{vertices.size()} * sizeof(Vec3) + u64{indices.size()} * sizeof(u32) +
         u64{meshes.size()} * sizeof(Mesh) + u64{instances.size()} * sizeof(gfx::InstanceDesc);
}

bool build_overhead_source(const SceneData& scene, const OverheadSourceOptions& options,
                           OverheadSource& out, std::string* error) {
  out = OverheadSource{};
  const geometry::ClusterMesh& mesh = scene.lod.mesh;
  const bool levels = !scene.lod.lod.empty();
  if (levels && scene.lod.lod.size() != mesh.clusters.size()) {
    if (error != nullptr) *error = "overhead map: the scene's clusters and their levels differ";
    return false;
  }
  for (const geometry::ClusterMeshPart& part : scene.parts) {
    if (u64{part.first_cluster} + part.cluster_count > mesh.clusters.size()) {
      if (error != nullptr) *error = "overhead map: a mesh's clusters are past the scene's";
      return false;
    }
  }
  // The largest scale each mesh is placed at: its error is in mesh space, the map's in metres.
  Vector<f32> scales;
  scales.resize(scene.parts.size());
  for (f32& s : scales)
    s = 1.0f;
  for (const gfx::InstanceDesc& instance : scene.instances) {
    if (instance.mesh < scales.size())
      scales[instance.mesh] = std::max(scales[instance.mesh], instance.scale_max);
  }
  const auto kept = [&](u32 cluster, f32 threshold) {
    if (!levels) return true;
    const geometry::ClusterLodDesc& lod = scene.lod.lod[cluster];
    return lod.own_error <= threshold && lod.parent_error > threshold;
  };
  // Double the error until the copy fits. Ten doublings are 64 m: every mesh at its coarsest cut,
  // which is then kept whatever it takes.
  f32 cut = options.error_m;
  for (u32 attempt = 0; attempt < 10; ++attempt) {
    u64 bytes = 0;
    for (u32 p = 0; p < scene.parts.size(); ++p) {
      if (p == scene.terrain_mesh) continue;
      const geometry::ClusterMeshPart& part = scene.parts[p];
      for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
        if (!kept(c, cut / scales[p])) continue;
        const geometry::ClusterDesc& cluster = mesh.clusters[c];
        bytes += u64{cluster.vertex_count} * sizeof(Vec3);
        bytes += u64{cluster.triangle_count} * 3 * sizeof(u32);
      }
    }
    if (bytes <= options.budget_bytes) break;
    cut *= 2.0f;
  }
  out.error_m = cut;
  out.meshes.resize(scene.parts.size());
  for (u32 p = 0; p < scene.parts.size(); ++p) {
    OverheadSource::Mesh& m = out.meshes[p];
    m.first_index = out.indices.size();
    if (p == scene.terrain_mesh) continue;
    const geometry::ClusterMeshPart& part = scene.parts[p];
    bool there = true;
    bool any = false;
    for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
      if (!kept(c, cut / scales[p])) continue;
      const geometry::ClusterDesc& cluster = mesh.clusters[c];
      if (u64{cluster.vertex_offset} + cluster.vertex_count > mesh.vertices.size() ||
          u64{cluster.triangle_offset} + cluster.triangle_count > mesh.triangles.size()) {
        there = false;
        continue;
      }
      const u32 base = out.vertices.size();
      for (u32 v = 0; v < cluster.vertex_count; ++v) {
        const Vec3 at = mesh.vertices[cluster.vertex_offset + v];
        m.lo = any ? Vec3{std::min(m.lo.x, at.x), std::min(m.lo.y, at.y), std::min(m.lo.z, at.z)}
                   : at;
        m.hi = any ? Vec3{std::max(m.hi.x, at.x), std::max(m.hi.y, at.y), std::max(m.hi.z, at.z)}
                   : at;
        any = true;
        out.vertices.push_back(at);
      }
      for (u32 t = 0; t < cluster.triangle_count; ++t) {
        const u32 packed = mesh.triangles[cluster.triangle_offset + t];
        out.indices.push_back(base + (packed & 0xffu));
        out.indices.push_back(base + ((packed >> 8) & 0xffu));
        out.indices.push_back(base + ((packed >> 16) & 0xffu));
      }
    }
    m.index_count = out.indices.size() - m.first_index;
    if (!there) ++out.meshes_missing;
  }
  for (u32 i = 0; i < scene.instances.size(); ++i) {
    const gfx::InstanceDesc& instance = scene.instances[i];
    if (instance.terrain != 0) continue;  // the ground
    if (i < scene.instance_joints.size() && scene.instance_joints[i] != 0) continue;  // a body
    if (instance.mesh >= out.meshes.size() || out.meshes[instance.mesh].index_count == 0) continue;
    out.instances.push_back(instance);
  }
  return true;
}

OverheadMap::~OverheadMap() {
  ENGINE_ASSERT(!buffer_.buffer.valid(), "OverheadMap: destroy(device) before it goes");
}

void OverheadMap::create(OverheadSource source) {
  source_ = std::move(source);
  static_entries_.clear();
  static_wide_.clear();
  index_instances(source_, {source_.instances.data(), source_.instances.size()}, static_entries_,
                  static_wide_);
  tail_.clear();
  tail_entries_.clear();
  tail_wide_.clear();
  const u32 cells = gfx::k_overhead_cells * gfx::k_overhead_cells;
  steps_.resize(cells);
  masks_.resize(cells);
  words_.resize(cells);
  for (u32 i = 0; i < cells; ++i) {
    steps_[i] = k_no_height;
    masks_[i] = 0;
    words_[i] = gfx::k_overhead_open;
  }
  blocks_.clear();
  blocks_.resize(gfx::k_overhead_blocks * gfx::k_overhead_blocks);
  base_steps_ = 0;
  have_base_ = false;
  stats_ = OverheadStats{};
  tail_changes_ = ~u64{0};
  uploaded_ = false;
}

void OverheadMap::index_instances(const OverheadSource& source,
                                  std::span<const gfx::InstanceDesc> instances,
                                  Vector<Entry>& entries, Vector<u32>& wide) {
  entries.clear();
  wide.clear();
  for (u32 i = 0; i < instances.size(); ++i) {
    const gfx::InstanceDesc& instance = instances[i];
    const OverheadSource::Mesh& mesh = source.meshes[instance.mesh];
    const Span2 x = instance_span(instance, mesh, 0);
    const Span2 z = instance_span(instance, mesh, 2);
    const i64 x0 = block_of(x.lo), x1 = block_of(x.hi);
    const i64 z0 = block_of(z.lo), z1 = block_of(z.hi);
    if (x1 - x0 >= k_wide_blocks || z1 - z0 >= k_wide_blocks ||
        (x1 - x0 + 1) * (z1 - z0 + 1) > k_wide_blocks) {
      wide.push_back(i);
      continue;
    }
    for (i64 bz = z0; bz <= z1; ++bz) {
      for (i64 bx = x0; bx <= x1; ++bx)
        entries.push_back(Entry{block_key(bx, bz), i});
    }
  }
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    return a.key != b.key ? a.key < b.key : a.instance < b.instance;
  });
}

bool OverheadMap::shelters(const gfx::InstanceDesc& instance) const noexcept {
  return instance.terrain == 0 && instance.mesh < source_.meshes.size() &&
         source_.meshes[instance.mesh].index_count != 0;
}

void OverheadMap::index_tail() {
  index_instances(source_, {tail_.data(), tail_.size()}, tail_entries_, tail_wide_);
  stats_.tail = tail_.size();
}

void OverheadMap::set_tail(std::span<const gfx::InstanceDesc> tail) {
  tail_.clear();
  for (const gfx::InstanceDesc& instance : tail) {
    if (shelters(instance)) tail_.push_back(instance);
  }
  index_tail();
}

template <class Visit>
void OverheadMap::visit_block(i64 bx, i64 bz, const Vector<Entry>& entries, Visit&& visit) const {
  const u64 key = block_key(bx, bz);
  auto at = std::lower_bound(entries.begin(), entries.end(), key,
                             [](const Entry& e, u64 k) { return e.key < k; });
  for (; at != entries.end() && at->key == key; ++at)
    visit(at->instance);
}

// The tail's records over a block, in no order: a record that only changed its place in the tail
// changes nothing.
u64 OverheadMap::tail_hash(i64 bx, i64 bz) const {
  u64 sum = 0;
  visit_block(bx, bz, tail_entries_,
              [&](u32 i) { sum += mix64(hash_bytes(&tail_[i], k_placed_bytes)); });
  for (const u32 i : tail_wide_)
    sum += mix64(hash_bytes(&tail_[i], k_placed_bytes));
  return sum;
}

// One instance's triangles over one block: every sub-cell whose centre a triangle covers, seen from
// above, takes its bit and offers its height there to the cell. The highest height and the union of
// the bits do not depend on the order the triangles come in.
void OverheadMap::raster(const gfx::InstanceDesc& instance, i64 bx, i64 bz) {
  const OverheadSource::Mesh& mesh = source_.meshes[instance.mesh];
  const f64 corner_x = static_cast<f64>(bx) * k_block_m;
  const f64 corner_z = static_cast<f64>(bz) * k_block_m;
  const Span2 sx = instance_span(instance, mesh, 0);
  const Span2 sz = instance_span(instance, mesh, 2);
  if (sx.hi < corner_x || sx.lo > corner_x + k_block_m || sz.hi < corner_z ||
      sz.lo > corner_z + k_block_m)
    return;
  // From the block's corner in x and z, from the instance's own world cell in y: whole cells apart
  // and exact, so a scene moved by whole cells fills the same heights.
  const Vec4& rx = instance.rows[0];
  const Vec4& ry = instance.rows[1];
  const Vec4& rz = instance.rows[2];
  const f32 ox = static_cast<f32>(static_cast<f64>(instance.cell.x) * k_world_cell_m - corner_x +
                                  static_cast<f64>(rx.w));
  const f32 oz = static_cast<f32>(static_cast<f64>(instance.cell.z) * k_world_cell_m - corner_z +
                                  static_cast<f64>(rz.w));
  const i64 cell_steps = static_cast<i64>(instance.cell.y) * k_steps_per_world_cell;
  const auto place = [&](Vec3 v) {
    return Vec3{(rx.x * v.x + rx.y * v.y + rx.z * v.z + ox) * k_sub_per_m,
                ry.x * v.x + ry.y * v.y + ry.z * v.z + ry.w,
                (rz.x * v.x + rz.y * v.y + rz.z * v.z + oz) * k_sub_per_m};
  };
  const f32 last = static_cast<f32>(k_sub_side - 1);
  for (u32 t = mesh.first_index; t < mesh.first_index + mesh.index_count; t += 3) {
    const Vec3 a = place(source_.vertices[source_.indices[t]]);
    const Vec3 b = place(source_.vertices[source_.indices[t + 1]]);
    const Vec3 c = place(source_.vertices[source_.indices[t + 2]]);
    // The sub-cells whose centres are inside the triangle's box: none for most small triangles.
    const f32 x0 = std::max(std::ceil(std::min({a.x, b.x, c.x}) - 0.5f), 0.0f);
    const f32 x1 = std::min(std::floor(std::max({a.x, b.x, c.x}) - 0.5f), last);
    const f32 z0 = std::max(std::ceil(std::min({a.z, b.z, c.z}) - 0.5f), 0.0f);
    const f32 z1 = std::min(std::floor(std::max({a.z, b.z, c.z}) - 0.5f), last);
    if (!(x0 <= x1 && z0 <= z1)) continue;
    const f32 area = (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
    if (!(std::fabs(area) > 1.0e-9f)) continue;  // edge on from above: a wall shelters nothing
    const f32 inv = 1.0f / area;
    for (i32 iz = static_cast<i32>(z0); iz <= static_cast<i32>(z1); ++iz) {
      const f32 pz = static_cast<f32>(iz) + 0.5f;
      for (i32 ix = static_cast<i32>(x0); ix <= static_cast<i32>(x1); ++ix) {
        const f32 px = static_cast<f32>(ix) + 0.5f;
        const f32 wa = ((b.x - px) * (c.z - pz) - (b.z - pz) * (c.x - px)) * inv;
        const f32 wb = ((c.x - px) * (a.z - pz) - (c.z - pz) * (a.x - px)) * inv;
        const f32 wc = 1.0f - wa - wb;
        if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
        const f32 y = wa * a.y + wb * b.y + wc * c.y;
        const i64 step =
            static_cast<i64>(std::floor(y * gfx::k_overhead_steps + 0.5f)) + cell_steps;
        const i32 height = static_cast<i32>(std::clamp<i64>(step, -(i64{1} << 30), i64{1} << 30));
        const u32 cx = static_cast<u32>(bx * k_block_cells + ix / 4) & (gfx::k_overhead_cells - 1);
        const u32 cz = static_cast<u32>(bz * k_block_cells + iz / 4) & (gfx::k_overhead_cells - 1);
        const u32 at = cz * gfx::k_overhead_cells + cx;
        steps_[at] = std::max(steps_[at], height);
        masks_[at] = static_cast<u16>(masks_[at] | (1u << ((iz & 3) * 4 + (ix & 3))));
      }
    }
  }
  stats_.triangles += mesh.index_count / 3;
}
static_assert(gfx::k_overhead_sub == 4);  // the shifts above

void OverheadMap::fill(i64 bx, i64 bz) {
  const u32 x0 = wrapped_block(bx) * gfx::k_overhead_block_cells;
  const u32 z0 = wrapped_block(bz) * gfx::k_overhead_block_cells;
  for (u32 z = z0; z < z0 + gfx::k_overhead_block_cells; ++z) {
    for (u32 x = x0; x < x0 + gfx::k_overhead_block_cells; ++x) {
      steps_[z * gfx::k_overhead_cells + x] = k_no_height;
      masks_[z * gfx::k_overhead_cells + x] = 0;
    }
  }
  visit_block(bx, bz, static_entries_,
              [&](u32 i) { raster(source_.instances[i], bx, bz); });
  for (const u32 i : static_wide_)
    raster(source_.instances[i], bx, bz);
  visit_block(bx, bz, tail_entries_, [&](u32 i) { raster(tail_[i], bx, bz); });
  for (const u32 i : tail_wide_)
    raster(tail_[i], bx, bz);
  ++stats_.filled;
}

// A block's words, from its heights and the base they count from.
void OverheadMap::pack(u32 slot_x, u32 slot_z) {
  const u32 x0 = slot_x * gfx::k_overhead_block_cells;
  const u32 z0 = slot_z * gfx::k_overhead_block_cells;
  for (u32 z = z0; z < z0 + gfx::k_overhead_block_cells; ++z) {
    for (u32 x = x0; x < x0 + gfx::k_overhead_block_cells; ++x) {
      const u32 at = z * gfx::k_overhead_cells + x;
      if (masks_[at] == 0) {
        words_[at] = gfx::k_overhead_open;
        continue;
      }
      const i64 from_base = static_cast<i64>(steps_[at]) - base_steps_;
      words_[at] = gfx::overhead_word(
          static_cast<i32>(std::clamp<i64>(from_base, -32767, 32767)), masks_[at]);
    }
  }
}

bool OverheadMap::update(WorldPos eye, u32 ahead) {
  if (!valid()) return false;
  stats_.filled = 0;
  stats_.ahead = 0;
  stats_.triangles = 0;
  bool changed = false;
  // The heights count from the bottom of the eye's own world cell: 1,024 m either way is in reach.
  const i64 base = static_cast<i64>(std::floor(eye.y / k_world_cell_m)) * k_steps_per_world_cell;
  const bool rebased = !have_base_ || base != base_steps_;
  base_steps_ = base;
  have_base_ = true;
  stats_.base_y = static_cast<f64>(base) / static_cast<f64>(gfx::k_overhead_steps);
  const i64 ex = block_of(eye.x);
  const i64 ez = block_of(eye.z);
  const i64 reach = gfx::k_overhead_reach_blocks;
  const i64 ring = reach + 1;
  for (i64 dz = -ring; dz <= ring; ++dz) {
    for (i64 dx = -ring; dx <= ring; ++dx) {
      const bool seen = dx >= -reach && dx <= reach && dz >= -reach && dz <= reach;
      if (!seen && stats_.ahead >= ahead) continue;
      const i64 bx = ex + dx;
      const i64 bz = ez + dz;
      const u32 wx = wrapped_block(bx);
      const u32 wz = wrapped_block(bz);
      Block& block = blocks_[wz * gfx::k_overhead_blocks + wx];
      const u64 hash = tail_.empty() ? 0 : tail_hash(bx, bz);
      if (block.filled && block.x == bx && block.z == bz && block.tail_hash == hash) continue;
      fill(bx, bz);
      block = Block{bx, bz, hash, true};
      if (!rebased) pack(wx, wz);
      if (!seen) ++stats_.ahead;
      changed = true;
    }
  }
  if (rebased) {
    for (u32 z = 0; z < gfx::k_overhead_blocks; ++z) {
      for (u32 x = 0; x < gfx::k_overhead_blocks; ++x)
        pack(x, z);
    }
    changed = true;
  }
  if (changed) ++stats_.updates;
  return changed;
}

bool OverheadMap::record(const gfx::Device& device, const GpuScene& scene, u64 tail_changes,
                         WorldPos eye, u32 slot, u32 frames_in_flight, gfx::RenderGraph& graph,
                         gfx::GpuTimer* timer, gfx::OverheadParams& block, gfx::RgBuffer& buffer,
                         std::string* error) {
  ENGINE_ASSERT(valid(), "OverheadMap::record before create");
  if (staging_.size() != frames_in_flight) {
    destroy(device);
    if (!gfx::create_buffer(device, gfx::k_overhead_bytes,
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                                gfx::BufferUsage::TransferDst,
                            false, buffer_, error))
      return false;
    staging_.resize(frames_in_flight);
    for (gfx::BufferResource& b : staging_) {
      if (!gfx::create_buffer(device, gfx::k_overhead_bytes, gfx::BufferUsage::TransferSrc, true, b,
                              error))
        return false;
    }
  }
  if (tail_changes != tail_changes_) {
    tail_changes_ = tail_changes;
    tail_.clear();
    for (u32 i = scene.static_instance_count(); i < scene.instance_count(); ++i) {
      const gfx::InstanceDesc* record = scene.instance_record(i);
      if (record != nullptr && shelters(*record)) tail_.push_back(*record);
    }
    index_tail();
  }
  const bool changed = update(eye);
  // The last frame's readers are what a copy waits for.
  buffer = graph.import_buffer("overhead map", buffer_, gfx::PipelineStage::ComputeShader,
                               gfx::MemoryAccess::ShaderRead);
  block = params(eye, buffer_.address);
  if (!changed && uploaded_) return true;
  uploaded_ = true;
  std::memcpy(staging_[slot].mapped, words_.data(), gfx::k_overhead_bytes);
  const gfx::BufferHandle from = staging_[slot].buffer;
  const gfx::BufferHandle to = buffer_.buffer;
  const gfx::RgBuffer target = buffer;
  graph.add_pass(
      "overhead map", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(target, gfx::Access::TransferWrite); },
      [timer, from, to](gfx::CommandList cb, gfx::RenderGraph&) {
        if (timer != nullptr) timer->begin(cb, "overhead");
        cb.copy_buffer(from, to, gfx::BufferCopy{0, 0, gfx::k_overhead_bytes});
        if (timer != nullptr) timer->end(cb);
      });
  return true;
}

void OverheadMap::destroy(const gfx::Device& device) noexcept {
  if (buffer_.buffer.valid()) gfx::destroy_buffer(device, buffer_);
  for (gfx::BufferResource& b : staging_)
    gfx::destroy_buffer(device, b);
  buffer_ = gfx::BufferResource{};
  staging_.clear();
  uploaded_ = false;
}

}  // namespace engine::renderer

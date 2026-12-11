#include <domain/geometry/cluster_file.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/named_parts.h>
#include <systems/renderer/scene.h>

#include <algorithm>

namespace engine::renderer {

bool picked_part(const GpuScene& scene, u32 instance, u32 cluster, PickedPart& out) noexcept {
  out = PickedPart{};
  const u32 mesh = scene.instance_mesh(instance);
  const SceneData& data = scene.data();
  if (mesh >= data.parts.size() || mesh >= data.sources.size()) return false;
  const geometry::ClusterMeshPart& range = data.parts[mesh];
  const SourceMesh& source = data.sources[mesh];
  // A map that is not one word a cluster of this mesh is no map of its clusters: say nothing.
  if (source.named_parts.empty() || source.cluster_named_part.size() != range.cluster_count ||
      cluster < range.first_cluster || cluster - range.first_cluster >= range.cluster_count) {
    return false;
  }
  const u32 part = source.cluster_named_part[cluster - range.first_cluster];
  if (part >= source.named_parts.size()) return false;
  const geometry::ClusterFileNamedPart& record = source.named_parts[part];
  const std::span<const u8> strings(source.named_part_strings.data(),
                                    source.named_part_strings.size());
  out.part = part;
  out.mesh = mesh;
  out.node = record.node;
  out.name = geometry::named_part_string(strings, record.name);
  if (record.extras != geometry::k_no_named_part_extras)
    out.extras = geometry::named_part_string(strings, record.extras);
  return true;
}

void frame_parts(const GpuScene& scene, std::span<const u32> ids, Vector<FramePart>& out) {
  out.clear();
  struct Hit {
    u64 key = 0;  // instance << 32 | part
    u32 cluster = 0;
  };
  Vector<Hit> hits;
  for (usize p = 0; p + k_id_words <= ids.size(); p += k_id_words) {
    const u32 instance = ids[p + 0];
    const u32 cluster = ids[p + 1];
    if (instance == k_no_id) continue;
    PickedPart picked;
    if (!picked_part(scene, instance, cluster, picked)) continue;
    hits.push_back(Hit{u64{instance} << 32 | picked.part, cluster});
  }
  std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
    return a.key != b.key ? a.key < b.key : a.cluster < b.cluster;
  });
  for (u32 i = 0; i < hits.size(); ++i) {
    const Hit& hit = hits[i];
    if (i == 0 || hit.key != hits[i - 1].key) {
      FramePart part;
      part.instance = static_cast<u32>(hit.key >> 32);
      part.part = static_cast<u32>(hit.key & 0xffffffffu);
      out.push_back(std::move(part));
    }
    FramePart& part = out[out.size() - 1];
    ++part.pixels;
    if (part.clusters.empty() || part.clusters[part.clusters.size() - 1] != hit.cluster)
      part.clusters.push_back(hit.cluster);
  }
}

}  // namespace engine::renderer

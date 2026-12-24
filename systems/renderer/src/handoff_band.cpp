#include <domain/gfx/cluster_cull.h>
#include <systems/renderer/handoff_band.h>
#include <systems/renderer/scene.h>

namespace engine::renderer {

u32 declared_handoff_band(const scene_gen::HandoffBand& declared, f32 proj_scale) noexcept {
  // Written so that a NaN takes the way out too: a generator's number is outside input.
  if (!(declared.pixel_m > 0.0f) || !(proj_scale > 0.0f)) return 0;
  const f32 centre = declared.pixel_m * proj_scale;
  if (!(centre < 655.35f)) return 0;
  const f32 fade = declared.fade > 0.0f ? (declared.fade < 1.0f ? declared.fade : 1.0f) : 0.0f;
  const f32 half = 0.5f * fade * centre;
  return gfx::pack_handoff_band(centre - half, centre + half);
}

void mesh_handoff_bands(std::span<const SceneMeshInfo> info, f32 proj_scale, Vector<u32>& out) {
  out.clear();
  for (u32 m = 0; m < info.size(); ++m) {
    const u32 band = declared_handoff_band(info[m].handoff, proj_scale);
    if (band == 0) continue;
    if (out.empty()) out.resize(static_cast<u32>(info.size()), 0u);
    out[m] = band;
  }
}

u32 mesh_handoff_band(std::span<const u32> bands, u32 mesh, u32 session) noexcept {
  if (mesh >= bands.size() || bands[mesh] == 0) return session;
  // The ends compared in the word's own centimetres (its high half).
  return (bands[mesh] >> 16) < (session >> 16) ? bands[mesh] : session;
}

}  // namespace engine::renderer

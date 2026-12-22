#include "renderer_log.h"

#include <domain/gfx/resolve_classes.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_reach.h>

namespace engine::renderer {

namespace {

tunables::Bool water_wet_reach{
    "renderer.water.wet_reach", false,
    "A ground pixel of a scene with water walks the shore records and the banks' tree only where "
    "one of them can wet it, asked of one cell of a table built when the scene is loaded; the same "
    "picture. Read when a scene is loaded (water.md, The wet ground's reach table; R330)"};

}  // namespace

bool water_wet_reach_tunable() noexcept { return water_wet_reach.get(); }

void water_wet_reach_specialize(gfx::Specialization& spec, bool table) noexcept {
  if (table) spec.set(gfx::k_spec_water_wet_reach, 1u);
}

void water_wet_reach_specialize_class(gfx::Specialization& spec, bool table,
                                      u32 resolve_class) noexcept {
  water_wet_reach_specialize(
      spec, table && (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0);
}

void water_reach_upload(const Vector<gfx::WaterShore>& shores,
                        const Vector<gfx::InstanceDesc>& instances, gfx::WetReach& reach,
                        Vector<u8>& bytes) {
  reach = gfx::WetReach{};
  bytes.clear();
  if (!water_wet_reach_tunable()) return;
  Vector<u32> cells;
  gfx::build_wet_reach(shores, instances, reach, cells);
  if (reach.width != 0u) gfx::wet_reach_bytes(shores, reach, cells, bytes);
  ENGINE_LOG_INFO(log_renderer, "water wet reach", log::field("records", shores.size()),
                  log::field("width", reach.width), log::field("height", reach.height),
                  log::field("cells_held", reach.cells_held),
                  log::field("cell_m", reach.width != 0u ? 1.0f / reach.inv_cell : 0.0f),
                  log::field("bytes", u64{cells.size()} * sizeof(u32)));
}

bool water_reach_pins(const gfx::WetReach& reach, const SceneData& data, u32 mesh,
                      std::string* error) {
  if (reach.width == 0u || mesh >= data.mesh_info.size()) return false;
  if (!data.mesh_info[mesh].water.has_value()) return false;
  if (error != nullptr)
    *error = "a water instance is held where it was loaded by renderer.water.wet_reach";
  return true;
}

}  // namespace engine::renderer

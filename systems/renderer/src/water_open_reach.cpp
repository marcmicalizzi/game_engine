#include "renderer_log.h"
#include "scene_ground_plan.h"

#include <core/profiling/startup_trace.h>  // stages only: timing, never logic
#include <domain/gfx/open_reach.h>
#include <domain/gfx/resolve_classes.h>
#include <systems/renderer/water_open_reach.h>

#include <chrono>
#include <utility>

namespace engine::renderer {

static_assert(gfx::k_open_reach_nodes == scene_gen::k_open_reach_block);
static_assert(gfx::k_open_reach_words == scene_gen::k_open_reach_block_words);
static_assert(gfx::k_open_reach_clear == scene_gen::k_open_reach_no_block);

void hold_scene_open_water(const scene::Scene& file, const scene_gen::Ground& ground,
                           SceneDesc& out) {
  if (!scene_gen::open_reach_enabled()) return;
  const scene::WaterBody* open = nullptr;
  for (const scene::WaterBody& body : file.water)
    if (body.open && open == nullptr) open = &body;
  if (open == nullptr) return;
  ENGINE_STARTUP_STAGE("open water's reach");
  const auto began = std::chrono::steady_clock::now();
  LazyPool pool;  // made here for the heights alone: the read's other pools come and go beside it
  OpenReachLoad& load = out.open_reach;
  load.flooded = scene_gen::hold_open_water({file.water.data(), file.water.size()},
                                            static_cast<f64>(out.terrain.extent), ground,
                                            LazyPool::get(&pool), out.terrain.exclusion,
                                            &load.report);
  load.ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
  load.mask_bytes = out.terrain.exclusion.open_reach().bytes();
  const scene_gen::OpenReachReport& r = load.report;
  if (!load.flooded) {
    if (r.left != nullptr)
      ENGINE_LOG_WARN(log_renderer, "open water's reach not found: drawn as without it",
                      log::field("body", open->name), log::field("why", r.left));
    return;
  }
  ENGINE_LOG_INFO(log_renderer, "open water's reach", log::field("ms", load.ms),
                  log::field("spacing_mm", r.spacing_mm), log::field("nodes_x", r.nodes_x),
                  log::field("nodes_z", r.nodes_z), log::field("dry_nodes", r.dry_nodes),
                  log::field("rim_nodes", r.rim_nodes), log::field("basins", r.basins),
                  log::field("mask_bytes", load.mask_bytes));
  if (r.spacing_mm != r.spacing_asked_mm)
    ENGINE_LOG_WARN(log_renderer, "open water's reach is asked at a wider spacing",
                    log::field("asked_mm", r.spacing_asked_mm),
                    log::field("used_mm", r.spacing_mm));
  // Every place by name, so a bay that dried is read here and not found in a picture.
  for (const scene_gen::OpenReachBasin& basin : r.largest)
    ENGINE_LOG_INFO(log_renderer, "ground the open water cannot get to",
                    log::field("x_m", basin.x), log::field("z_m", basin.z),
                    log::field("area_m2", basin.area_m2));
}

JsonValue open_reach_summary(const OpenReachLoad& load) {
  const scene_gen::OpenReachReport& r = load.report;
  JsonValue out = JsonValue::object();
  out.set("ms", JsonValue(load.ms));
  out.set("spacing_mm", JsonValue(r.spacing_mm));
  out.set("spacing_asked_mm", JsonValue(r.spacing_asked_mm));
  out.set("nodes_x", JsonValue(r.nodes_x));
  out.set("nodes_z", JsonValue(r.nodes_z));
  out.set("runs", JsonValue(r.runs));
  out.set("dry_nodes", JsonValue(r.dry_nodes));
  out.set("rim_nodes", JsonValue(r.rim_nodes));
  out.set("mask_bytes", JsonValue(load.mask_bytes));
  out.set("basins", JsonValue(r.basins));
  JsonValue largest = JsonValue::array();
  for (const scene_gen::OpenReachBasin& basin : r.largest) {
    JsonValue one = JsonValue::object();
    one.set("x_m", JsonValue(basin.x));
    one.set("z_m", JsonValue(basin.z));
    one.set("area_m2", JsonValue(basin.area_m2));
    largest.push_back(std::move(one));
  }
  out.set("largest", std::move(largest));
  return out;
}

bool upload_water_open_reach(const gfx::Device& device, const SceneData& data, u32 mesh,
                             const gfx::ResolveMaterial& material, gfx::ResolveMaterial& optics,
                             gfx::BufferResource& buffer, std::string* error) {
  const scene_gen::OpenReach& reach = data.terrain.exclusion.open_reach();
  if (reach.empty() || !data.mesh_info[mesh].water.has_value()) return true;
  const SceneWater& water = *data.mesh_info[mesh].water;
  if (water.channel || !water.body.open || water.body.shape.fill.has_value()) return true;
  if (buffer.size == 0) {
    // Node (0, 0) from the body's instance: the shader's `centre` is that instance's place, and no
    // shader holds a world coordinate (ADR-0053).
    const gfx::InstanceDesc* here = nullptr;
    for (const gfx::InstanceDesc& instance : data.instances)
      if (instance.mesh == mesh && here == nullptr) here = &instance;
    if (here == nullptr) return true;  // no instance, no plane
    const f64 x = static_cast<f64>(here->cell.x) * k_world_cell_m +
                  static_cast<f64>(here->rows[0].w);
    const f64 z = static_cast<f64>(here->cell.z) * k_world_cell_m +
                  static_cast<f64>(here->rows[2].w);
    gfx::OpenReachMask mask;
    mask.corner = Vec2{static_cast<f32>(static_cast<f64>(reach.corner_x_mm()) * 0.001 - x),
                       static_cast<f32>(static_cast<f64>(reach.corner_z_mm()) * 0.001 - z)};
    mask.inv_spacing = static_cast<f32>(1000.0 / static_cast<f64>(reach.spacing_mm()));
    mask.blocks_x = reach.blocks_x();
    mask.blocks_z = reach.blocks_z();
    Vector<u8> bytes;
    gfx::open_reach_bytes(mask, reach.table(), reach.bits(), bytes);
    if (!gfx::upload_buffer(device, bytes.data(), bytes.size(), gfx::BufferUsage::Storage, buffer,
                            error))
      return false;
  }
  if (gfx::set_open_reach(material, optics, buffer.address)) return true;
  if (error != nullptr)
    *error = "water: the open body's mask was offered an entry that is not its optics";
  return false;
}

void water_open_reach_specialize(gfx::Specialization& spec, bool mask) noexcept {
  if (mask) spec.set(gfx::k_spec_water_open_reach, 1u);
}

void water_open_reach_specialize_class(gfx::Specialization& spec, bool mask,
                                       u32 resolve_class) noexcept {
  water_open_reach_specialize(
      spec, mask && (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0);
}

}  // namespace engine::renderer

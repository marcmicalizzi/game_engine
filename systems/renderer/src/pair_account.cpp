#include <domain/geometry/flora_species.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/pair_account.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain_levels.h>
#include <systems/renderer/tile_layout.h>

namespace engine::renderer {
namespace {
tunables::Bool caster_policy{"renderer.flora.caster_policy", true,
                             "Use each flora species' traced and cascaded caster policy"};
}

u32 mesh_caster_policy(const SceneData& scene, u32 mesh) noexcept {
  // **A body's surface stops no light** (S107; water.md, "Where the water is"): whether a point
  // holds a body's water is the body's own answer, and where it does the water branch lights what
  // is under the surface itself (the sun's query asked where its refracted ray leaves the surface).
  // As a caster the surface answered a second time, by where a ray crosses its level: ground under
  // the level but outside the outline, dry by the body's definition, lay in its shadow and under it
  // as under a lid. So no light's ray meets it and no cascade draws it; it is drawn as before.
  // **A channel's sheet is the same water** (S108; water.md, "A sheet of water stops no light"):
  // its branch lights its bed through the same refracted query, and as a caster a clear curtain
  // shadowed its own foot and the bed under it as a wall would (the plunge's case measured a tenth
  // of the pool's light gone under a spout), and a sheet under a bank's ground laid a line of
  // shadow along the waterline.
  if (mesh < scene.mesh_info.size() && scene.mesh_info[mesh].water.has_value())
    return gfx::k_instance_untraced | (1u << gfx::k_instance_cascade_shift);
  // **A far tile under an untraced stand light** (R412; renderer.md, "The far forest", "How it
  // casts"): its own switch, read at the load into `FarForestData::stand_light`, so the GPU scene's
  // per-mesh policy (`GpuScene::create`) and the pair accounting here give the tile the same bits.
  // Off is nothing: the tile has no species and takes 0 below, as it always has.
  if (scene.far_forest.stand_light != FarStandLight::Off &&
      far_forest_mesh(scene.far_forest, mesh))
    return far_stand_policy(scene.far_forest.stand_light);
  // **The scene's word over the species'** (T151): the switch turns the species table off and never
  // what a scene wrote. A mesh with neither has the defaults, which are no bit at all.
  const geometry::FloraSpeciesInfo* species =
      caster_policy.get() && mesh < scene.sources.size()
          ? geometry::flora_species_info(scene.sources[mesh].species)
          : nullptr;
  const geometry::FloraCasterPolicy casters =
      mesh_casters(mesh < scene.mesh_info.size() ? &scene.mesh_info[mesh] : nullptr, species);
  u32 policy = 0;
  if (casters.cascades != geometry::k_flora_all_cascades) {
    const u32 nearest = casters.cascades < 6u ? casters.cascades : 6u;
    policy |= (nearest + 1u) << gfx::k_instance_cascade_shift;
  }
  if (casters.rest_pose) policy |= gfx::k_instance_shadow_rest;
  if (!casters.traced) policy |= gfx::k_instance_untraced;
  return policy;
}

geometry::FloraCasterPolicy mesh_casters(const SceneMeshInfo* info,
                                         const geometry::FloraSpeciesInfo* species) noexcept {
  geometry::FloraCasterPolicy out;
  if (species != nullptr) out = species->casters;
  if (info == nullptr) return out;
  const SceneMeshInfo::CasterPolicy& asked = info->caster_policy;
  if (asked.untraced.has_value()) out.traced = !*asked.untraced;
  if (asked.cascades.has_value()) {
    out.cascades = *asked.cascades >= gfx::k_max_shadow_cascades ? geometry::k_flora_all_cascades
                                                                 : static_cast<u8>(*asked.cascades);
  }
  if (asked.rest_pose.has_value()) out.rest_pose = *asked.rest_pose;
  return out;
}

u32 reserved_tile_pairs(u32 pairs) noexcept {
  return block_capacity(pairs, k_block_pair_granularity);
}

PairAccount account_pairs(const SceneData& scene, const ResolvedSettings& settings,
                          const TerrainLevelSet* rings) noexcept {
  PairAccount a;
  a.instances = scene.instances.size();
  a.prefix_pairs = scene.pair_count;
  a.tail_floor = scene.dynamic ? reserved_tile_pairs(scene.tail_floor_pairs) : 0;
  for (const gfx::InstanceDesc& instance : scene.instances) {
    if (instance.mesh >= scene.parts.size()) continue;
    const u64 pairs = scene.parts[instance.mesh].cluster_count;
    const u32 flags = instance.flags | mesh_caster_policy(scene, instance.mesh);
    if ((flags & gfx::k_instance_untraced) != 0) {
      a.untraced_pairs += pairs;
      if ((flags & gfx::k_instance_static_rt) != 0) a.untraced_static_pairs += pairs;
    } else if ((flags & gfx::k_instance_static_rt) != 0)
      a.static_pairs += pairs;
  }
  if (rings != nullptr && settings.terrain_levels && rings->valid() && !settings.stream) {
    for (u32 level = 1; level < rings->level_count(); ++level) {
      const auto c = rings->capacity(level);
      a.slot_pairs += u64{c.slots} * c.clusters_per_slot;
    }
  }
  return a;
}

bool pairs_fit(const PairAccount& a, std::string* error) noexcept {
  if (a.fixed_pairs() <= a.limit) return true;
  if (error != nullptr) {
    *error = "the scene's pairs do not fit: its " + std::to_string(a.instances) +
             " loaded instances hold " + std::to_string(a.prefix_pairs) +
             " pairs, the terrain rings' slots " + std::to_string(a.slot_pairs) +
             " and one tile of its streamed instances " + std::to_string(a.tail_floor) + ", " +
             std::to_string(a.minimum_pairs()) + " of the " + std::to_string(a.limit) + " " +
             a.named +
             "; stream the scene's instances (--world), place fewer, or lower terrain.rings.* "
             "and --terrain-far";
  }
  return false;
}

JsonValue pair_account_summary(const PairAccount& a, TerrainLevelSet* rings) {
  JsonValue out = JsonValue::object();
  out.set("prefix_pairs", a.prefix_pairs);
  out.set("ring_slot_pairs", a.slot_pairs);
  out.set("fixed_pairs", a.fixed_pairs());
  out.set("tail_floor_pairs", a.tail_floor);
  out.set("tail_live_pairs", u64{0});
  out.set("tail_reserved_pairs", u64{0});
  out.set("tail_hole_pairs", u64{0});
  out.set("pair_count", a.fixed_pairs());
  out.set("limit", a.limit);
  out.set("untraced_pairs", a.untraced_pairs);
  out.set("static_form_pairs", a.static_pairs);
  out.set("admission_eligible_pairs", a.frame_pairs(false));
  JsonValue levels = JsonValue::array();
  if (rings != nullptr) {
    for (u32 level = 1; level < rings->level_count(); ++level) {
      const auto c = rings->capacity(level);
      JsonValue ring = JsonValue::object();
      ring.set("level", level);
      ring.set("slots_reserved", c.slots);
      // A tile the terrain's holes leave empty (`grid_vertices` 0, W189) holds no slot.
      u64 used = 0;
      u64 live = 0;
      for (const auto& chunk : rings->chunks(level)) {
        used += chunk.grid_vertices != 0 ? 1u : 0u;
        live += chunk.lod.mesh.clusters.size();
      }
      ring.set("slots_used", used);
      ring.set("reserved_tile_pairs", c.clusters_per_slot);
      ring.set("reserved_pairs", u64{c.slots} * c.clusters_per_slot);
      ring.set("live_pairs", live);
      levels.push_back(std::move(ring));
    }
  }
  out.set("rings", std::move(levels));
  out.set("placement_rings", JsonValue::array());
  return out;
}
}  // namespace engine::renderer

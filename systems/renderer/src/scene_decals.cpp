// A scene's projected decals (decals.h; docs/subsystems/renderer.md, "Projected decals"; roadmap
// R467): the file's list read and checked, and the set a renderer writes behind a frame's lights.

#include <systems/renderer/decals.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <cmath>
#include <renderer_log.h>
#include <scene_decals.h>
#include <span>
#include <string>
#include <utility>

namespace engine::renderer {

namespace {

bool within(f32 v, f32 lo, f32 hi) noexcept { return std::isfinite(v) && v >= lo && v <= hi; }

// Why `in` is no decal, or null with `out` filled but for its mesh.
const char* read_decal(const scene::Decal& in, DecalDesc& out) {
  if (!std::isfinite(in.position.x) || !std::isfinite(in.position.y) ||
      !std::isfinite(in.position.z) || !world_cell_valid(in.position))
    return "position is not a place in the world";
  if (!within(in.size.x, 0.001f, 1000.0f) || !within(in.size.y, 0.001f, 1000.0f) ||
      !within(in.size.z, 0.001f, 1000.0f))
    return "size is not three extents in [0.001, 1000] m";
  const Quat q = in.rotation;
  const f32 turn = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  if (!std::isfinite(turn) || turn < 1.0e-6f) return "rotation is not a turn";
  if (!within(in.opacity, 0.0f, 1.0f)) return "opacity is not in [0, 1]";
  if (!within(in.fade_start_deg, 0.0f, 89.0f) || !within(in.fade_end_deg, 1.0f, 90.0f) ||
      in.fade_end_deg < in.fade_start_deg + 1.0f)
    return "fade_start_deg and fade_end_deg are not 0 <= start, start + 1 <= end <= 90";
  out.name = in.name;
  out.material = in.material;
  out.position = in.position;
  out.turn = normalize(q);
  out.size = in.size;
  out.opacity = in.opacity;
  out.cos_full = std::cos(radians(in.fade_start_deg));
  out.cos_none = std::max(0.0f, std::cos(radians(in.fade_end_deg)));  // 90 degrees is just below
  return nullptr;
}

}  // namespace

bool read_scene_decals(const scene::Scene& file, const std::string& path, SceneDesc& out,
                       std::string& error) {
  out.decals.clear();
  if (file.decals.size() > gfx::k_max_decals) {
    error = path + ": decals: " + std::to_string(file.decals.size()) + " decals, more than the " +
            std::to_string(gfx::k_max_decals) + " a scene holds";
    return false;
  }
  for (u32 i = 0; i < file.decals.size(); ++i) {
    const scene::Decal& in = file.decals[i];
    DecalDesc decal;
    std::string why;
    const SceneProp* holder = nullptr;
    for (const SceneProp& prop : out.props) {
      if (prop.name == in.prop) holder = &prop;
    }
    if (in.prop.empty()) {
      why = "names no \"prop\"";
    } else if (holder == nullptr) {
      why = "the scene has no prop named \"" + in.prop + "\"";
    } else if (const char* bad = read_decal(in, decal); bad != nullptr) {
      why = bad;
    } else {
      decal.mesh = holder->mesh;
    }
    if (!why.empty()) {
      error = path + ": decals " + std::to_string(i) + " (\"" + in.name + "\"): " + why;
      return false;
    }
    out.decals.push_back(std::move(decal));
  }
  return true;
}

u32 drop_refused_decals(Vector<DecalDesc>& decals, std::span<const u32> proxy_of) {
  u32 kept = 0;
  for (u32 i = 0; i < decals.size(); ++i) {
    const u32 mesh = decals[i].mesh;
    if (mesh < proxy_of.size() && proxy_of[mesh] == mesh) continue;
    if (kept != i) decals[kept] = std::move(decals[i]);
    ++kept;
  }
  const u32 omitted = decals.size() - kept;
  if (omitted == 0) return 0;
  ENGINE_LOG_INFO(log_renderer, "decals left out by the scene's policy",
                  log::field("decals", omitted));
  decals.resize(kept);
  return omitted;
}

bool SceneDecals::reset(const SceneData& data, const GpuScene& scene, std::string* error) {
  cells_of_.clear();
  places_.clear();
  boxes_.clear();
  reach_.clear();
  grid_words_.clear();
  if (data.decals.empty()) return true;
  for (u32 i = 0; i < data.decals.size(); ++i) {
    const DecalDesc& decal = data.decals[i];
    // The file's own, and not the default a cached container carries behind them, so that an index
    // is refused or taken alike on a cache's hit and its miss (`SourceMesh::file_materials`).
    u32 held = 0;
    if (decal.mesh < data.sources.size()) {
      const SourceMesh& source = data.sources[decal.mesh];
      held = std::min<u32>(source.data.materials.size(), source.file_materials);
    }
    const u32 base = scene.mesh_material_base(decal.mesh);
    if (decal.material >= held || base == gfx::k_no_texture) {
      if (error != nullptr) {
        *error = "decals " + std::to_string(i) + " (\"" + decal.name + "\"): material " +
                 std::to_string(decal.material) + ", and its prop's file has " +
                 std::to_string(held);
      }
      return false;
    }
    gfx::DecalPlace place;
    place.turn = decal.turn;
    place.size = decal.size;
    gfx::DecalBox box;
    box.material = base + decal.material;
    box.opacity = decal.opacity;
    box.cos_full = decal.cos_full;
    box.cos_none = decal.cos_none;
    cells_of_.push_back(to_cell(decal.position));
    places_.push_back(place);
    boxes_.push_back(box);
    reach_.push_back(gfx::decal_reach(place));
  }
  grid_words_.resize(gfx::k_decal_grid_words);
  return true;
}

u64 SceneDecals::write(const WorldEye& eye, u8* out) noexcept {
  if (cells_of_.empty()) return 0;
  for (u32 i = 0; i < cells_of_.size(); ++i) {
    places_[i].centre = relative(cells_of_[i], eye);
    gfx::place_decal(places_[i], boxes_[i]);
    reach_[i] = gfx::decal_reach(places_[i]);
  }
  return gfx::write_decal_block(std::span<const gfx::DecalBox>(boxes_.data(), boxes_.size()),
                                std::span<const gfx::ResolveLight>(reach_.data(), reach_.size()),
                                std::span<u32>(grid_words_.data(), grid_words_.size()), out);
}

u32 resolve_decals_offset() noexcept { return static_cast<u32>(k_resolve_decals_offset); }

void decals_specialize(gfx::Specialization& spec, bool decals) noexcept {
  if (decals) spec.set(gfx::k_spec_scene_decals, static_cast<u32>(k_resolve_decals_offset));
}

}  // namespace engine::renderer

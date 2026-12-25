#pragma once

// **The bound's arithmetic for one instance, and what it knows of a tile's meshes** (roadmap W170;
// docs/subsystems/texture.md, "Stage 1: the bound, built", item 5). The level a pixel of an
// instance can read is a function of where the instance stands, how large it is drawn and how
// densely its mesh is mapped. The evaluation over the whole instance table, a tile about to be
// drawn and a tile's instance just placed must all give the same answer, so there is one copy of it
// here, with no device in it. `TextureArrivals` keeps, per slot of the mesh room, the held textures
// the slot's mesh samples: reserved at the load, so that learning an arrival allocates nothing.
// gpu_scene_texture_bound.cpp uses both; texture_arrival_tests.cpp holds them with no device.

#include "texture_bound_reserve.h"

#include <core/base/assert.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/cluster_cull.h>

#include <algorithm>
#include <cmath>
#include <span>

namespace engine::renderer {

// Past any footprint: what a mesh no instance places has, and, negated, the density of a texture
// that must be whole wherever it is seen (level 0 at any distance).
inline constexpr f64 k_texture_never = 1.0e30;

// A held texture a mesh samples, and log2 of its least UV units a metre there; times the image's
// shorter side, that is its texels a metre at scale 1 along the least stretched direction of any
// triangle.
struct TextureUser {
  u32 texture = 0;
  f64 log2_texels_per_m = 0.0;
};

// An observer: where, log2 of cos^2 of the angle to the frame's corner over the pixels a radian at
// its centre, and the nearest a surface is taken to be.
struct TextureView {
  WorldPos eye{};
  f64 log2_c2_over_f = 0.0;
  f64 near_m = 0.01;
};

// An instance against an eye: metres from the eye to the sphere round its mesh (negative inside
// it), and log2 of its largest axis scale. Not drawn: a record of no size, as an empty slot's is.
// Whole: one that deforms, whose mesh the density was measured at rest, so nothing bounds it.
struct TextureReach {
  f64 gap = 0.0;
  f64 log2_scale = 0.0;
  bool drawn = false;
  bool whole = false;
};

// `sphere` is in mesh space: xyz the centre, w the radius.
inline TextureReach texture_instance_reach(const gfx::InstanceDesc& instance, Vec4 sphere,
                                           WorldPos eye) noexcept {
  const auto w = [](f32 v) { return static_cast<f64>(v); };
  TextureReach out;
  f64 scale = 0.0;  // the largest axis scale: the length of the 3x4's largest column
  for (u32 c = 0; c < 3; ++c) {
    const Vec4* r = instance.rows;
    const f64 x = w(c == 0 ? r[0].x : c == 1 ? r[0].y : r[0].z);
    const f64 y = w(c == 0 ? r[1].x : c == 1 ? r[1].y : r[1].z);
    const f64 z = w(c == 0 ? r[2].x : c == 1 ? r[2].y : r[2].z);
    scale = std::max(scale, std::sqrt(x * x + y * y + z * z));
  }
  if (!(scale > 0.0)) return out;
  const auto row = [&](const Vec4& r, i32 cell) {
    return static_cast<f64>(cell) * k_world_cell_m + w(r.w) + w(r.x) * w(sphere.x) +
           w(r.y) * w(sphere.y) + w(r.z) * w(sphere.z);
  };
  const WorldPos centre{row(instance.rows[0], instance.cell.x),
                        row(instance.rows[1], instance.cell.y),
                        row(instance.rows[2], instance.cell.z)};
  out.gap = length(centre - eye) - w(sphere.w) * scale;
  out.log2_scale = std::log2(scale);
  out.drawn = true;
  out.whole = instance.deform != gfx::k_invalid_deform;
  return out;
}

// Log2 of the least footprint a pixel can have on the instance over its scale, for an eye anywhere
// within `lead` metres of the view's: what is added to log2 texels a metre to get log2 texels a
// pixel.
inline f64 texture_footprint(const TextureReach& reach, const TextureView& view,
                             f64 lead) noexcept {
  if (reach.whole) return -k_texture_never;
  return std::log2(std::max(reach.gap - lead, view.near_m)) + view.log2_c2_over_f -
         reach.log2_scale;
}

// Log2 of the shorter side of a texture's level 0.
inline f64 texture_log2_side(u32 width, u32 height) noexcept {
  return std::log2(static_cast<f64>(std::max(1u, std::min(width, height))));
}

// The finest level a pixel at `footprint` can read of a texture of that shorter side.
inline u32 texture_level(f64 log2_texels_per_m, f64 log2_side, f64 footprint, f64 margin) noexcept {
  const f64 lambda = log2_texels_per_m + log2_side + footprint - margin;
  return lambda <= 0.0 ? 0u : static_cast<u32>(std::min(std::floor(lambda), 31.0));
}

// **The held textures a tile's meshes sample**, by the mesh's slot in the room. A mesh names a
// texture at most once here and has at most `k_users_a_record` a material, so its users live at the
// place its records have in the room's material arena and no slot has a list of its own.
class TextureArrivals {
 public:
  static constexpr u32 k_users_a_record = k_mesh_textures_a_material;  // a material's slots

  // At the load: a room whose first mesh is `first_mesh`, of `slots` meshes and `records` material
  // records. Nothing after this allocates.
  void create(u32 first_mesh, u32 slots, u32 records) {
    first_mesh_ = first_mesh;
    slots_.assign(slots, Slot{});
    users_.assign(records * k_users_a_record, TextureUser{});
  }

  u32 first_mesh() const noexcept { return first_mesh_; }
  u32 slots() const noexcept { return slots_.size(); }

  // A mesh arrived in the slot of `mesh`, its records at `first_record` of the arena.
  void begin(u32 mesh, u32 first_record, u32 records, Vec4 sphere) noexcept {
    ENGINE_ASSERT(in_room(mesh), "a tile's mesh is in the mesh room");
    ENGINE_ASSERT(u64{first_record + records} * k_users_a_record <= users_.size(),
                  "a mesh's records are in the arena");
    slots_[mesh - first_mesh_] =
        Slot{sphere, first_record * k_users_a_record, 0, records * k_users_a_record};
  }
  // It samples `texture`; twice is once, at the lesser density.
  void add(u32 mesh, u32 texture, f64 log2_texels_per_m) noexcept {
    Slot& slot = slots_[mesh - first_mesh_];
    for (u32 u = slot.first; u < slot.first + slot.count; ++u) {
      if (users_[u].texture != texture) continue;
      users_[u].log2_texels_per_m = std::min(users_[u].log2_texels_per_m, log2_texels_per_m);
      return;
    }
    ENGINE_ASSERT(slot.count < slot.room, "a mesh samples at most five textures a material");
    if (slot.count < slot.room)
      users_[slot.first + slot.count++] = TextureUser{texture, log2_texels_per_m};
  }
  void forget(u32 mesh) noexcept {
    if (in_room(mesh)) slots_[mesh - first_mesh_] = Slot{};
  }

  // Whether `mesh` is a tile's and samples a held texture: false for every mesh of the load.
  bool holds(u32 mesh) const noexcept {
    return in_room(mesh) && slots_[mesh - first_mesh_].count != 0;
  }
  std::span<const TextureUser> users(u32 mesh) const noexcept {
    if (!holds(mesh)) return {};
    const Slot& slot = slots_[mesh - first_mesh_];
    return {users_.data() + slot.first, slot.count};
  }
  Vec4 sphere(u32 mesh) const noexcept {
    return in_room(mesh) ? slots_[mesh - first_mesh_].sphere : Vec4{};
  }

 private:
  struct Slot {
    Vec4 sphere{};
    u32 first = 0;  // its first user in `users_`
    u32 count = 0;
    u32 room = 0;
  };
  bool in_room(u32 mesh) const noexcept {
    return mesh >= first_mesh_ && mesh - first_mesh_ < slots_.size();
  }

  u32 first_mesh_ = 0;
  Vector<Slot> slots_;
  Vector<TextureUser> users_;
};

}  // namespace engine::renderer

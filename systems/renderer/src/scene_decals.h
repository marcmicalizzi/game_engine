#pragma once

// The scene file's `decals` (engine.scene.Decal; decals.h, renderer.md "Projected decals"; R467),
// read by `read_scene_file` once its props are, and where a frame keeps their block.

#include <core/containers/vector.h>
#include <domain/gfx/ground_detail.h>
#include <domain/gfx/light_grid.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>

#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::renderer {

// Every decal of the file into `out.decals`: false with a sentence naming the decal and the field,
// or the count when the file names more than `gfx::k_max_decals`. After `out.props`, whose meshes
// they name.
bool read_scene_decals(const scene::Scene& file, const std::string& path, SceneDesc& out,
                       std::string& error);

// **A decal goes with its prop** (renderer.md, "Content classes at load"): one whose prop the
// scene's policy refused is left out, whether the policy omits or puts a box, since the box's one
// grey material stands for a mesh and is no picture to lay on a wall. `proxy_of` is
// `LoadAdmission::proxy_of`, a mesh's own index where the mesh itself is its box. The rest keep
// their order. Returns how many were left out.
u32 drop_refused_decals(Vector<DecalDesc>& decals, std::span<const u32> proxy_of);

// From a frame's lights to the block, in a slot's resolve buffer: behind the lights, the shadow
// maps' block, the ground's detail, the sky's block and the light grid's room. A pipeline is made
// with it before a view is laid out, so it may not depend on how many there are: scene_renderer.cpp
// asserts that it is where its own layout has them.
inline constexpr u64 k_resolve_decals_offset =
    ((sizeof(gfx::ResolveLight) * u64{k_frame_lights} + sizeof(gfx::ShadowMapParams) +
      sizeof(gfx::GroundDetailParams) + sizeof(gfx::SkyParams) + 15) &
     ~u64{15}) +
    sizeof(gfx::LightGrid) + u64{gfx::k_light_grid_words} * sizeof(u32);

// From the reference path tracer's own copy of the lights to its block.
inline constexpr u64 k_reference_decals_offset = sizeof(gfx::ResolveLight) * u64{k_frame_lights};
static_assert(k_resolve_decals_offset % 16 == 0 && k_reference_decals_offset % 16 == 0);

}  // namespace engine::renderer

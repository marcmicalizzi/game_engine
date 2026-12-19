#pragma once

// The scene file's `water` block (engine.scene.WaterBody; docs/subsystems/water.md), read by
// `read_scene_file` in one call after its placement entries and before its terrain.

#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>

#include <schemas/scene.h>
#include <string>
#include <string_view>

namespace engine::renderer {

// The block's bodies through the water capability's placement generator ("water", found in the
// scene-generator registry like any generator): one mesh and one instance per body, appended after
// everything `out` has so far, each mesh's `SceneMeshInfo` carrying the body and its resolved
// shading (`SceneWater`) and the origin "water". Nothing for a file with no block — the scene is
// then the one it always was. False with a sentence for a build that carries no water capability
// (ENGINE_WITH_WATER off, the minimal build), or a body the capability refuses.
// `claimed` (R266; water_live.md, "Beside baked water"): the name of the body a live domain the
// host runs starts from, or empty. That body, when the file has it, its shape is not a grid and the
// file has a grid body to draw the domain (the claim follows the drawing), is handed to the
// generator named as claimed (W227), which reads and checks it as every body and makes no mesh and
// no instance of it; its description goes to `out.live_water_start`. Every other body is read
// exactly as with `claimed` empty, and every body's error names it by its place in the file.
// R266, W227 (water_live.md, "Beside baked water"): the one rule that decides the claim, for the
// reader's ask of the host and for the read itself: the index in `file.water` of the body named
// `start_body` when it is not a grid body and the file has a grid body to draw the live domain,
// else `file.water.size()` (nothing is claimed).
u32 claimed_water_body(const scene::Scene& file, std::string_view start_body) noexcept;

bool read_scene_water(const scene::Scene& file, const std::string& path, const std::string& dir,
                      const TerrainSampler& ground, std::string_view claimed, SceneDesc& out,
                      std::string& error);

// The file's `water_channels` (engine.scene.WaterChannel; docs/subsystems/water.md, "Channels";
// roadmap S96) through the water capability's placement generator "water_channel": one mesh and
// one instance per channel, appended after the bodies, each mesh's `SceneMeshInfo` carrying a
// `SceneWater` whose `channel` is set and whose `body` holds the channel's optics under a
// body's names. Nothing for a file with none. False with a sentence for a build without the water
// capability, or a channel it refuses. With `look` (W335, `SceneFileOptions::live_water_look`) a
// channel with a point inside an area whose tier is `Mixed` keeps its mesh and its description and
// has no instance: the host draws that area's reach live, and nothing is drawn twice.
bool read_scene_water_channels(const scene::Scene& file, const std::string& path,
                               const std::string& dir, const TerrainSampler& ground, bool look,
                               SceneDesc& out, std::string& error);

// W224 (water_live.md, "A mask region over a live domain"): the ground mask regions that name a
// live area (`TerrainMaskRegion.live_water`), checked as the terrain block is read: the region
// names no other outline, the file has an area of that name, and the host answers
// `SceneFileOptions::live_water_cells`. False with a sentence naming the region otherwise.
bool check_live_mask_regions(const scene::Scene& file, const scene::TerrainMasks& masks,
                             const SceneFileOptions& options, std::string& error);

// W224: each such region of `out.terrain.masks` given its outline, the area's wet cells at tick 0
// as the host makes them (`live_water_cells`, asked with `out.terrain` less its masks and
// `out.world`), and its name taken out, so the build and its key see cells and never a name. Run
// after the ground is composed and before the read's sampler is made. Nothing for a scene with no
// such region. False with the host's sentence, naming the region and the area.
bool resolve_live_mask_regions(const scene::Scene& file, const SceneFileOptions& options,
                               SceneDesc& out, std::string& error);

}  // namespace engine::renderer

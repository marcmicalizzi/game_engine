#pragma once

// **A scene's pipeline list as the name of its cache file** (roadmap R381; gfx.md, "A file a list";
// docs/experiments/pipelines-before-the-first-frame.md, section 3). With
// `renderer.pipelines.cache_by_list` on, the device keeps a pipeline cache a list in place of one
// that holds every pipeline of every scene, device build and shader that ever drew under a root; a
// host names the list here, where a load begins, and the device reads that list's file and no more.
//
// **The name is the list as the scene file predicts it, not the list the load ends with.** The
// load's heaviest pipeline, the resolve, is started the moment the scene file has been read
// (early_pipelines.h), before the mesh files have said what they declare, and it has to be made
// through the list's cache or the file would be missing the one entry worth keeping. So the facts
// are the scene file's (`predict_resolve_variant`), read with no mesh file opened. **A prediction
// the load corrects costs nothing and is never wrong**: every pipeline the load makes, foreseen or
// not, goes into the file it named, and the next load of the scene predicts the same name and
// finds them there. Two scenes that predict one list share its file, which is the union of what
// the two made.
//
// What is hashed: every field of every description (`describe_scene_pipelines`), the names of the
// whole list (`scene_pipeline_list`), and the SPIR-V hash of the resolve's embedded module. The
// last is what makes a build whose resolve changed start a file of its own: entries of the older
// module can never be asked for again and cannot be dropped from a cache, so they would be read at
// every launch from then on (T305). The other modules' hashes are left out, being small, and a
// shader manifest's edited module is not read here: a developer's edits grow the list's file.

#include <core/base/types.h>
#include <domain/gfx/rhi.h>

namespace engine::gfx {
class Device;
}

namespace engine::renderer {

struct RenderSettings;
struct ResolvedSettings;
struct SceneDesc;

// The list's name: a function of the description, the settings resolved without the scene
// (`resolve_settings` with no `SceneData`, as the early compile resolves them), the target's
// format and the tunables the load reads. Never 0. Opens no mesh file and needs no device.
u64 scene_pipeline_list_key(const SceneDesc& desc, const ResolvedSettings& resolved,
                            gfx::Format color_format);

// The name for a load on `device`, or 0 at once, nothing read, when the device does not keep a
// cache a list (`gfx::Device::pipeline_cache_by_list`).
u64 scene_pipeline_list_for(const gfx::Device& device, const SceneDesc& desc,
                            const RenderSettings& settings, gfx::Format color_format);

// `scene_pipeline_list_for`, and the list opened (`gfx::Device::open_pipeline_list`). A host calls
// it once the scene file is read (or the mesh is named) and before `start_early_resolve`.
u64 open_scene_pipeline_list(gfx::Device& device, const SceneDesc& desc,
                             const RenderSettings& settings, gfx::Format color_format);

}  // namespace engine::renderer

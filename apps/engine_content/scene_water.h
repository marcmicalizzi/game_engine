#pragma once

// **The water a command of engine-content plans a scene over** (roadmap W383;
// docs/subsystems/scene_gen.md, "Water that is joined"; docs/subsystems/apps.md,
// "engine-content --tunable"): the switch `water.open_reach` on this command line, and the one call
// the planning commands hold a scene's open body to its reach with. What a command plans has to be
// what a load of the scene plans under the same switch, or the load does not find it, or finds a
// plan made over a sea that is not there.

#include <core/base/types.h>
#include <domain/scene_gen/exclusion.h>

#include <schemas/scene.h>
#include <span>
#include <string_view>

namespace engine::jobs {
class JobSystem;
}

namespace engine::content {

// Whether this command reads a scene's water: the ones that plan over it and the ones that read the
// scene through the renderer's reader. `flow` does in its `solve` alone.
bool reads_scene_water(std::string_view command) noexcept;

// Takes every `--tunable <name=value,...>` off the command line, wherever it stands after the
// command, and sets what it names, so no command's own parser has to know it. A line that names
// none is left exactly as it came.
//
// **`water.open_reach` is the only name taken.** What a command writes is found again by a key that
// says nothing of any other tunable, so a value that moved a plan's bytes would be read by a load
// that was never given it; this switch moves a plan's key wherever it can move the plan
// (channels.md, "One plan").
//
// False, with a sentence on stderr, for a command that reads no scene's water, a missing value,
// another name or a value the switch refuses: the caller exits 2.
bool take_tunables(int& argc, char** argv);

// `scene_gen::hold_open_water` for a command, on the ground it plans over, `extent_m` the scene's
// terrain's own. With the switch off nothing is asked and nothing is written. With it on, one line
// on stderr says what of the scene the open body's water does not get to, or why that could not be
// found; the command's own output is not touched.
void hold_scene_water(const char* command, std::span<const scene::WaterBody> bodies, f64 extent_m,
                      const scene_gen::Ground& ground, jobs::JobSystem* jobs,
                      scene_gen::Exclusion& exclusion);

}  // namespace engine::content

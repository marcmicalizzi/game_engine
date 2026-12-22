#pragma once

// The derived steps capabilities hand to the content build (docs/subsystems/content_build.md): the
// audio capability's `.clip`, a manifest's "clips" (docs/subsystems/audio.md, "Built clips").
//
// **One definition, compiled into every host that runs a manifest** (roadmap T84): engine-content,
// and engine-host for its `content.build`, which compiles this file from here as engine-editor
// compiles engine-view's camera. It cannot live in `domain/content_build`, which links no
// capability, and a copy in each host would let the two hosts' clips drift apart. Both targets
// define ENGINE_DERIVED_STEPS_AUDIO=1 where the configuration has the audio capability; without it
// there is no step, and `unbuilt_step_arrays` is how a host says that a manifest asked for one.

#include <core/containers/vector.h>
#include <domain/content_build/content_build.h>

#include <span>
#include <string>

namespace engine::content {

// The steps this configuration has, in the order `build` asks them whether they take a source and
// a manifest's outputs are reported in.
std::span<const content_build::DerivedStep* const> derived_steps();

// The rule of an array of entries this build has no step for.
inline constexpr const char* k_rule_step_not_built = "derived.step_not_built";

// A warning for each array of `manifest` that lists entries for a step this build does not have,
// naming the array and the capability; none when it has every step the manifest asks for. Without
// it such entries were passed over in silence. `manifest` is one `read_manifest` has read.
Vector<content_build::Diagnostic> unbuilt_step_arrays(const std::string& manifest);

}  // namespace engine::content

#pragma once

// **The resolve's ambient by one probe a level** (roadmap R585; docs/subsystems/renderer.md, "One
// probe a level"): the setting, and what it does to a resolve pipeline. The read is
// domain/gfx/shaders/gi_read_one.slang, which a bounce's hit reads by under a setting of its own
// (`renderer.gi.hit_read_one`, R562).

#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.gi.resolve_read_one`, **off by default**. Read each time a resolve pipeline is chosen
// (`resolve_pipeline_choice`), so it is set before the renderer is made;
// `ResolvedSettings::gi_resolve_read_one` is the same answer where the cache is on.
bool gi_resolve_read_one_tunable() noexcept;
// Why the setting, on, does nothing for a resolve that traces (`traced`) or not; null where it is
// off or acts. The cache is filled by traced rays, so the modules that trace nothing have none to
// read and do not hold the read. `resolve_settings` logs it.
const char* gi_resolve_read_one_refused(bool traced) noexcept;
// Sets `gfx::k_spec_gi_resolve_read_one` on the `spec` of a resolve pipeline that traces, or of the
// water's reflection pass, while it is on; off, or where nothing is traced, leaves `spec` as it
// was, so every pipeline's words are the ones before R585.
void gi_resolve_read_one_specialize(gfx::Specialization& spec, bool traced) noexcept;

}  // namespace engine::renderer

#include <domain/gfx/gi_cache.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gi_read_one.h>

namespace engine::renderer {

namespace {

// Off until its grain has been looked at in a dark cave and at a cut (R585).
tunables::Bool resolve_read_one{
    "renderer.gi.resolve_read_one", false,
    "The resolve reads the world-space cache by one probe a level, its cell and face drawn at "
    "random a pixel and a frame by the weights the full read blends with, instead of eight cells a "
    "face a level: fewer dependent reads for grain the accumulation has to average and a biased "
    "light where cells are young; renderer.gi.spread has no part in it. A reflection's hit reads "
    "the same way (renderer.md, One probe a level). Refused, and said in the log, where the "
    "resolve traces nothing: there is no cache there. Read when the resolve's pipelines are made: "
    "set it before the renderer is"};

}  // namespace

bool gi_resolve_read_one_tunable() noexcept { return resolve_read_one.get(); }

const char* gi_resolve_read_one_refused(bool traced) noexcept {
  if (traced || !gi_resolve_read_one_tunable()) return nullptr;
  return "this resolve traces nothing, so there is no bounce's cache to read";
}

void gi_resolve_read_one_specialize(gfx::Specialization& spec, bool traced) noexcept {
  if (traced && gi_resolve_read_one_tunable()) spec.set(gfx::k_spec_gi_resolve_read_one, 1u);
}

}  // namespace engine::renderer

#include <domain/gfx/dark_room.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/dark_room.h>

namespace engine::renderer {

namespace {

tunables::Int dark_room_terms{
    "renderer.debug.dark_room_terms", 0, 0, static_cast<i64>(gfx::k_dark_room_all),
    "Diagnosis only, a wrong picture by design: terms out of what lights a surface, added: 1 the "
    "air's in-scatter, 2 a pixel's lean on the open sky where its cells hold few samples, 4 the "
    "sky's share of the hit fallback with its ladder kept, 8 the open sky's ambient where the "
    "bounce is off; 0, the default, none (renderer.md, A sealed room, reported term by term; "
    "R576). Read when the pipelines are made: set it before the renderer is"};

}  // namespace

u32 dark_room_terms_tunable() noexcept { return static_cast<u32>(dark_room_terms.get()); }

void dark_room_specialize(gfx::Specialization& spec) noexcept {
  const u32 terms = dark_room_terms_tunable();
  if (terms != 0u) spec.set(gfx::k_spec_dark_room_terms, terms);
}

u32 dark_room_terms_of(const gfx::Specialization& spec) noexcept {
  for (u32 i = 0; i < spec.count; ++i) {
    if (spec.ids[i] == gfx::k_spec_dark_room_terms) return spec.values[i];
  }
  return 0u;
}

}  // namespace engine::renderer

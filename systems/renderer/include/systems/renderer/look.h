#pragma once

// **The look between a scene, a run and the encode** (roadmap R472; docs/subsystems/renderer.md,
// "The look"). The curve is domain/gfx's (`gfx/look.h`, `look.slang`); here is how its four numbers
// come out of a scene file and into the encode pipeline's constants. Which of the run and the scene
// says it is `resolve_look` (settings.cpp).

#include <domain/gfx/look.h>
#include <domain/gfx/pipeline.h>

#include <bit>
#include <schemas/scene.h>

namespace engine::renderer {

// A scene's `Sky.look` as the curve's numbers, unchecked: `gfx::look_refusal` says whether they can
// be drawn, and the scene reader refuses the file where they cannot.
inline gfx::LookNumbers look_numbers(const scene::Look& look) noexcept {
  return gfx::LookNumbers{look.toe, look.contrast, look.shoulder, look.fade};
}

// frame_encode_look.slang's constants, by the ids it declares: the five terms as float bits. The
// ids are that module's own and no other module's of the pipeline (its vertex stage declares none).
inline gfx::Specialization look_specialization(const gfx::LookTerms& terms) noexcept {
  gfx::Specialization out;
  out.set(0, std::bit_cast<u32>(terms.gain))
      .set(1, std::bit_cast<u32>(terms.toe_in))
      .set(2, std::bit_cast<u32>(terms.toe_out))
      .set(3, std::bit_cast<u32>(terms.shoulder))
      .set(4, std::bit_cast<u32>(terms.fade));
  return out;
}

}  // namespace engine::renderer

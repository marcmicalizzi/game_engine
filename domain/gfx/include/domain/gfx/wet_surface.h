#pragma once

// **A surface the rain has wet, on the CPU** (roadmap W408; docs/subsystems/materials.md, "A wet
// surface"): the record a wet scene's material table opens with, what it points at, and the one
// number of the shader's term the upload needs. The term itself is `shaders/wet_surface.slang`'s,
// mirrored in double by the tests' `wet_surface_reference.h`.
//
// **Three kinds of entry of the material table**, each the size of a material and none named by a
// cluster: the record, always entry 0 of a table whose pipelines are given `k_spec_scene_wet`; the
// words, a float a table row; the bands, one a body of water that states one. A scene that states no
// wetness has none of them, and its table is the bytes it was.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>

#include <algorithm>
#include <cstddef>

namespace engine::gfx {

// The specialization constant material.slang's `k_scene_wet` is (W408): given, true, to the
// resolve's, the bounce's and the reference path tracer's pipelines where the scene states a wetness
// and a material that takes it, and to no pipeline otherwise. Unset, it is false.
inline constexpr u32 k_spec_scene_wet = 408u;

// Entry 0 of the table, mirrored by wet_surface.slang's `WetSurfaceRecord`. The indices are of table
// entries. The word at a material's `flags` stays zero, as the bands' does.
struct WetSurfaceRecord {
  f32 wetness = 0.0f;  // the rain's, the scene's one number, [0, 1]
  u32 first_word = 0;
  u32 word_count = 0;  // the rows that have a word: the table's when the words were laid
  u32 first_band = 0;
  u32 band_count = 0;
  u32 pad[6] = {};
  u32 no_flags = 0;
  u32 rest[20] = {};
};

// One entry of the words: `wet_surface_word` of 32 rows.
inline constexpr u32 k_wet_surface_words = 32u;
struct WetSurfaceWords {
  f32 word[k_wet_surface_words] = {};
};
// A row's word: 1 + the material's open porosity, and 0 for a row the scene says nothing of.
constexpr f32 wet_surface_word(f32 porosity) noexcept { return 1.0f + porosity; }

// A still body's wet band, mirrored by wet_surface.slang's `WetSurfaceBand`: the box of its outline
// in x and z and its level, metres from the corner of a world cell.
struct WetSurfaceBand {
  Vec3i cell;
  f32 level = 0.0f;
  Vec2 lo;
  Vec2 hi;
  f32 height = 0.0f;  // metres above the level where the wall is dry
  u32 pad[2] = {};
  u32 no_flags = 0;
  u32 rest[20] = {};
};

static_assert(sizeof(WetSurfaceRecord) == sizeof(ResolveMaterial));
static_assert(sizeof(WetSurfaceWords) == sizeof(ResolveMaterial));
static_assert(sizeof(WetSurfaceBand) == sizeof(ResolveMaterial));
static_assert(offsetof(WetSurfaceRecord, no_flags) == offsetof(ResolveMaterial, flags) &&
              offsetof(WetSurfaceBand, no_flags) == offsetof(ResolveMaterial, flags));

// wet_ground.slang's constants the roughness below reads (S99's; the gfx tests hold them to
// `wet_reference.h`'s). On a wall the damp and the film's roughness are a choice: no source read
// measures a wetted wall's gloss (wet-surfaces-grounding.md, "What the gloss does").
inline constexpr f32 k_wet_surface_porosity_full = 0.3f;
inline constexpr f32 k_wet_surface_damp = 0.7f;
inline constexpr f32 k_wet_surface_film_from = 0.85f;
inline constexpr f32 k_wet_surface_film_roughness = 0.05f;

// The roughness `wet_surface_term` gives a surface that is no metal: what decides, at the upload,
// whether a wet material may reflect the scene (`k_material_may_reflect`). Never above `roughness`,
// and it falls as `s` rises, so the least a scene can bring is at the most water it can bring.
inline f32 wet_surface_roughness(f32 roughness, f32 s, f32 porosity) noexcept {
  const f32 sat = std::clamp(s, 0.0f, 1.0f);
  const f32 grains = std::clamp(porosity / k_wet_surface_porosity_full, 0.0f, 1.0f);
  const f32 damp = roughness * (1.0f + (k_wet_surface_damp - 1.0f) * (sat * grains));
  const f32 standing =
      std::clamp((sat - k_wet_surface_film_from) / (1.0f - k_wet_surface_film_from), 0.0f, 1.0f);
  const f32 film = standing * standing;
  return damp + (std::min(damp, k_wet_surface_film_roughness) - damp) * film;
}

}  // namespace engine::gfx

#pragma once

// The town setting's material library (town_kit_commands.cpp; docs/experiments/static-town.md,
// "The town's pictures"; roadmap W433): families of a surface each, in a few colours. A family's
// colours share one normal picture and one surface picture (occlusion, roughness, metalness), as a
// town's plasters do, so a scene holds more materials than it holds reliefs. Drawn in code by
// kit_gltf.h's rule, so the pixels are the same from every toolchain.

#include "kit_gltf.h"

#include <core/base/types.h>

#include <string>

namespace engine::content::kit {

// The families, in the order of the table in town_kit_pictures.cpp.
enum Family : u32 {
  k_plaster,
  k_render,
  k_rubble,
  k_ashlar,
  k_brick,
  k_timber,
  k_plank,
  k_tile,
  k_slate,
  k_thatch,
  k_shingle,
  k_shutter,
  k_lead,
  k_iron,
  k_glass,
  k_moss,
  k_cobble,
  k_paving,
  k_family_count
};

// The colours of a family; its materials stand one after another in the library.
u32 family_colors(u32 family);
u32 first_material(u32 family);
// Every family's colours together, and the pictures they take: a colour each, two a family.
u32 town_material_count();
u32 town_picture_count();

// Material `index` of the library: its name and its three pictures, no factor of its own.
Material town_material(u32 index);

// Writes every picture into `dir`, `side` texels each way, and folds their pixels into `hash`.
bool write_town_pictures(const std::string& dir, u32 side, u64& hash, std::string& error);

}  // namespace engine::content::kit

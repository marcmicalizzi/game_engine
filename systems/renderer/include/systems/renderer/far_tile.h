#pragma once

// **The far tile** (G198; renderer.md, "The far tile"; geometry.md, "The far form"; scene_gen's
// far_tile.h): a tile mesh whose recipe names other placement meshes and where each stands, built
// as **one** rigid mesh of their far forms — each member built or found exactly as a near tile
// builds it (`load_placement_mesh`, the same derived-data entry), its far form read from its
// container or baked from its finest level (the same bytes), turned, scaled and moved to its place,
// and the whole clustered with its own DAG, one part a distinct material. So a ring past the first
// draws a tile's talus as one instance of a few clusters where the near ring drew forty meshes of a
// thousand each, and the meshes it stands for need not be resident.
//
// `load_placement_mesh` answers a far tile through this; a caller that wants the numbers calls it.

#include <core/base/types.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>

#include <string>

namespace engine::renderer {

// Moves whenever what the far tile's build makes from the same members' far forms moves, or what an
// import's far form is under a key that does not say so; in the far tile's derived-data key, and
// each offered level's, beside the far form's version. 2: a welded vertex keeps the mean of its
// copies' own normals; 3: copies weld only within 60 degrees (renderer.md, "The far tile"); 4: an
// import's grown islands stay inside its source's box (G355; geometry.md, "A grown island stays
// inside its source"), which moves the coarsest clusters its far form is held at. `far_lod_key` is
// over a load's own options, where the island rule is off, so the rule's constant is not in it; 5:
// the far tile's key takes the material pack's (G360), so an entry built with a pack before it did
// is not read by a load with none, whose key it stood under; 6: the recipe names a member from the
// derived-data root and not by its folder (G365), so an entry keyed by a recipe that held one
// answers for no recipe written now.
inline constexpr u32 k_far_tile_build_version = 6;

// The derived-data key of what is built **from** members under `lod`: the far tile's own entry and
// each offered level's (`offer_far_forms`), both of which start from it. `cluster_cache_key` over
// `identity` and the load's options as they are, and one word more only when an import under those
// options bounds its closed parts (G351; geometry.md, "A closed part stays inside its group's
// box"), so every key of a load that does not ask for the bound is the one it was. The key itself
// drops the bound where `loose_islands` is off, as it is in a load's own options, because a mesh
// built with such options never reads it; but a member is an import, built with
// `imported_lod_options`, and its far form is held at the vertices its coarsest clusters kept
// (`bake_far_form`), which the bound changes.
u64 far_lod_key(u64 identity, const geometry::ClusterLodOptions& lod) noexcept;

struct FarTileStats {
  u32 members = 0;           // distinct meshes it stands for
  u32 placements = 0;        // their placements
  u32 baked = 0;             // members whose container carried no far form (baked at load)
  u32 materials = 0;         // its parts
  u32 triangles = 0;         // its finest level
  u32 clusters = 0;          // every level: the pairs one instance of it takes
  u32 source_triangles = 0;  // the members' finest levels, summed over the placements
  f32 error_m = 0.0f;        // the largest honest error of a member's level, times its scale
  f64 members_ms = 0.0;      // loading the members
  f64 build_ms = 0.0;        // the merge and the DAG; for a cache hit, the read
  bool cache_hit = false;    // read whole from its derived-data entry, no member touched
};

// Builds the far tile `mesh` names (`scene_gen::is_far_tile`). False, with a sentence, for a recipe
// that does not read, a member that cannot be built, or a member with no far form (a deforming
// mesh).
bool load_far_tile(const scene_gen::PlacementMesh& mesh, const PlacementMeshOptions& options,
                   PlacementMeshData& out, std::string& error, FarTileStats* stats = nullptr);

}  // namespace engine::renderer

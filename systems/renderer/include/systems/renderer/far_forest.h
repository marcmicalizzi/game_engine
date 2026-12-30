#pragma once

// **The far forest** (docs/subsystems/renderer.md, "The far forest"; ADR-0059; roadmap R111): a
// streamed world's own trees past what its ring draws, as their species' coarsest form — the
// whole-tree impostor star where the flora container has one (flora.md, "The impostor chain") —
// merged per world tile into one rigid mesh of a few clusters and drawn as one instance of the
// load's prefix per tile. A world tile is drawn by the ring's tail or by the far forest, never by
// both and never by neither: the tail's blocks are keyed by the world's tile, and every tile whose
// block the tail holds with instances in it has its far instance parked out of every view; every
// other tile's is at its corner. The hand-off is decided by the same block list the tail is laid
// out from and rides the same table flip, so it is exact in the frame the tail changes.
//
// What the load builds (scene.cpp, `stream_authored`, through `far_forest_build.h`) is carried in
// `SceneData::far_forest`; `SceneRenderer` owns a `FarForestHandOff` over it and asks it what moves
// whenever a tail is handed over.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>

namespace engine::renderer {

// The world capability's tile key (`world::tile_key`, systems/world/tile_ring.h), mirrored because
// the renderer may not depend on the capability: the tail's blocks are named by it (engine-view's
// `ViewWorld::hand_over`), and the far forest finds a tile's block by it. `far_forest_tests.cpp`
// holds this spelling to the world's bits.
constexpr u64 far_tile_key(i32 x, i32 z) noexcept {
  return (u64{static_cast<u32>(x) ^ 0x80000000u} << 32) | u64{static_cast<u32>(z) ^ 0x80000000u};
}

// One world tile's far mesh and its instance in the prefix. `instance`, here and in `FarStandIn`,
// is written by `build_far_forest` as the place in the prefix and carried by `load_scene` past what
// the view policy leaves out (R538): what the load hands on indexes `SceneData::instances`.
struct FarForestTile {
  u64 key = 0;  // far_tile_key(x, z)
  i32 x = 0;    // the world tile, in tiles
  i32 z = 0;
  u32 mesh = 0;       // the scene mesh, one per tile
  u32 instance = 0;   // the loaded instance, in the prefix
  u32 trees = 0;      // instances merged into it
  u32 triangles = 0;  // its finest level's triangles
  WorldPos corner{};  // where it stands when drawn: the tile's corner at height zero
  // How it leans in a storm (W158; renderer.md, "The far forest leans"): its trees' mean foot
  // height, metres, each weighted by its height squared (the shear's least-squares pivot), and its
  // run of `FarForestData::mix`. Measured at the load from the placements, never cached.
  f32 foot_y = 0.0f;
  // The feet's spread about `foot_y` by the same weights, metres (the weighted root mean square of
  // each foot's height off it, W158-2): a tree whose foot is d off the pivot slides lean x d, so a
  // walk holds the tile's lean at `k_far_lean_slide_m` over it. Zero on flat ground.
  f32 foot_spread = 0.0f;
  u32 mix_begin = 0;
  u32 mix_count = 0;
};

// One source mesh's share of a far tile's lean: its trees' height squared over the tile's.
struct FarTileMix {
  u32 mesh = 0;  // the source scene mesh
  f32 weight = 0.0f;
};

// **A stand-in** (R537; renderer.md, "A mesh its coarsest form does not stand for";
// `renderer.far_forest.unfit_as_ring_form`): a streamed instance left out of its tile's merged mesh
// because its mesh's coarsest form is further from the mesh than the hand-off's distance allows, or
// too heavy to merge. It is drawn past the ring as an instance of the prefix of its own, of the
// form the outermost ring draws, where the scene placed it, and is parked and restored with its
// tile.
struct FarStandIn {
  u32 instance = 0;  // the loaded instance, in the prefix
  u32 mesh = 0;      // the outermost ring's form, a scene mesh the tail draws as well
  u32 tint = 0;      // its tint's code, 0 for none
  Transform3 transform;
  WorldPos origin{};
};

// One world tile's run of `FarForestData::stand_ins`. A tile may have a run and no `FarForestTile`,
// when every far instance on it is a stand-in.
struct FarStandInTile {
  u64 key = 0;  // far_tile_key of the tile
  u32 first = 0;
  u32 count = 0;
};

// **How a far stand is lit** (R412; renderer.md, "How it casts"; `renderer.far_forest.stand_light`,
// read once at the load by `far_forest_tunables` and carried in `FarForestData::stand_light`).
// `Off` is the far forest as ADR-0059 decision 4 has it: a rigid caster, traced and cascaded, its
// tiles' flags the bytes they were. `Untraced`: every far tile's instance is `k_instance_untraced`
// and in no cascade: no light's ray, no reflection's, refraction's or bounce's ray meets it, the
// reflections' far field leaves it out and no cascade draws it, while a traced picture's camera
// rays still do; its mesh, its cache key and where it is drawn are `Off`'s. It is the measurement's
// arm. `Statistics` is `Untraced` with the stand's own light in the resolve
// (docs/experiments/far-stand-reflectance-grounding.md, "The design"), refused by name at the read
// until that term exists.
enum class FarStandLight : u8 { Off = 0, Untraced = 1, Statistics = 2 };

// What the load reports about the far forest (engine-view's summary, the tests).
struct FarForestStats {
  u32 tiles = 0;             // far tiles built (one mesh and one prefix instance each)
  u32 trees = 0;             // streamed instances merged into them
  u32 skipped_small = 0;     // streamed instances under `min_height_m`
  u32 skipped_heavy = 0;     // streamed instances whose coarsest form passes `max_triangles`
  u32 skipped_textures = 0;  // instances of a mesh whose far materials have no built textures
  u32 meshes = 0;            // scene meshes the far forest draws
  u64 triangles = 0;         // finest level, all tiles
  u64 clusters = 0;          // every level, all tiles: the prefix pairs the far forest takes
  u32 cache_hits = 0;        // far tiles read from the derived-data cache
  u32 cache_misses = 0;      // built (and written, when the load writes the cache)
  f64 build_ms = 0.0;        // wall time of the far forest's load stage
  // R537, counted whatever the setting says, over the instances of `min_height_m` and more. A mesh
  // is **unfit** when a root cluster of it fails the engine's own LOD test at the distance the far
  // tile begins to be drawn from; one may be unfit and heavy both.
  u32 unfit_meshes = 0;
  u32 unfit_instances = 0;
  u32 heavy_meshes = 0;      // `skipped_heavy`'s, as meshes
  u32 stand_ins = 0;         // instances drawn as their ring form (0 with the setting off)
  // The unfit or heavy instances the setting, when on, had no form to stand in with, by what is
  // drawn of each past the ring: its coarsest form, merged as it was, or nothing.
  u32 left_merged = 0;
  u32 left_undrawn = 0;
  f32 worst_error_m = 0.0f;  // the largest geometric error of an unfit root, at `scale_max`
  u32 worst_mesh = ~0u;      // the scene mesh it is of
};

struct FarForestData {
  Vector<FarForestTile> tiles;  // sorted by key
  Vector<FarTileMix> mix;       // the tiles' runs, in tile order (W158)
  // Per source scene mesh, its mean lean under a unit load (`flora_mean_lean`, m per m): 0 for a
  // mesh that does not sway, and empty when the session poses no tail (W158).
  Vector<f32> mesh_lean;
  f32 tile_size = 0.0f;
  FarForestStats stats;
  // How its tiles are lit (R412), as the load read it: `mesh_caster_policy` gives a far tile's mesh
  // `far_stand_policy(stand_light)`. Never part of a tile's cache key: the meshes are the same.
  FarStandLight stand_light = FarStandLight::Off;
  // R537: the stand-ins, in tile order and the scene's within a tile, and each tile's run of them,
  // sorted by key. Both empty unless `renderer.far_forest.unfit_as_ring_form` was on at the load.
  Vector<FarStandIn> stand_ins;
  Vector<FarStandInTile> stand_in_tiles;
  bool empty() const noexcept { return tiles.empty() && stand_in_tiles.empty(); }
};

// Whether `mesh` is one of the far forest's tile meshes (R412). The load appends them one a tile,
// in tile order and with nothing between (`build_far_forest`), so tile k's mesh is the first's
// plus k: a test of the range and of that tile's own record, never a search and never a name.
inline bool far_forest_mesh(const FarForestData& far, u32 mesh) noexcept {
  if (far.tiles.empty() || mesh < far.tiles[0].mesh) return false;
  const u32 k = mesh - far.tiles[0].mesh;
  return k < far.tiles.size() && far.tiles[k].mesh == mesh;
}

// The caster policy bits (`gfx::InstanceDesc::flags` bits 2 to 6, renderer.md, "The caster
// policy") a far tile's instance takes under `light` (R412): none under `Off`, so the tile casts
// as ADR-0059 has it; `k_instance_untraced` and the cascade field at 1 ("the 0 nearest", no
// cascade) otherwise, the water surface's bits (S107) and never `k_instance_shadow_rest`, which
// with untraced would make the tile a field kind to the cull, the records and the resolve.
u32 far_stand_policy(FarStandLight light) noexcept;

// Where a far tile stands while the tail draws its tile: a million kilometres below its corner,
// where no view, no cascade and no camera ray reaches (renderer.md, "The far forest", "Parked, not
// hidden").
inline constexpr f64 k_far_park_depth_m = -1.0e9;

}  // namespace engine::renderer

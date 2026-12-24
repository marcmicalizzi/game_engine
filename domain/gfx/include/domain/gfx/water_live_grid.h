#pragma once

// **A live water body's grid** (docs/subsystems/water.md, "A body drawn from the live state";
// roadmap W192, first slice, 2026-11-27): what the pool's water stage reads to stand every vertex
// of a grid body at the bed plus the depth a buffer on the card holds this frame. The state itself
// is the shallow-water solver's (W191; ADR-0080): `nx * ny` cells, cell (x, z) at index
// `z * nx + x`, plane 0 of a copy the depth `h` in metres, and the bed beside it in metres above
// the grid's datum. The body's mesh is a regular grid with one vertex at every cell's centre, so a
// vertex finds its cell from its own mesh-space position (never its index: the cluster build
// reorders vertices, and LOD keeps original vertices, so the rule holds at every level).
//
// It rides in the water stage's `DeformDesc::cache`, which a water record never uses for a static
// cache (cluster_cull.h, `k_deform_stage_water`): no pinned struct and no shared buffer moves. A
// zero there is today's water stage, word for word.
//
// Mirrored three times on the shader side: in deform.slang (`WaterLiveGrid`, its last four words
// reserved), in water.slang (`WaterLiveRecord`, which the resolve reads) and in the renderer's
// live_fit.slang (`LiveGrid`, W241: the pass that fits a body's levels to its state, which reads
// what the pool's stage reads); pinned by the size table.

#include <core/base/types.h>

namespace engine::gfx {

struct WaterLiveGrid {
  // Plane 0 of the state copy the stage reads: `nx * ny` f32 depths, metres. The live state's
  // current copy (its writer chooses it on the host each recording), or a stand-in a test fills.
  // The live state's copy goes on behind it with `hu` and `hv`, m^2/s along the mesh's x and z, a
  // plane of `nx * ny` f32 each. Only the resolve reads those, and only with
  // `k_spec_water_live_detail` on (R274) and `manning_n` over 0: a grid drawn with both must have
  // all three planes, and one that has the depths alone leaves `manning_n` 0 or the constant unset.
  u64 state = 0;
  // `nx * ny` f32: the bed's height above the grid's datum, metres.
  u64 bed = 0;
  u32 nx = 0;
  u32 ny = 0;
  f32 cell_m = 0.0f;  // square cells
  // The datum less the body's level: the instance stands at the level, so a vertex's mesh-space
  // height is `level_offset + bed + h`, in that order (contraction is off; the test holds it).
  f32 level_offset = 0.0f;
  // Mesh-space (x, z) of cell (0, 0)'s low corner: cell (x, z) spans
  // [origin + x cell_m, origin + (x + 1) cell_m).
  f32 origin_x = 0.0f;
  f32 origin_z = 0.0f;
  // A cell at or below this depth is dry (the solver's `dry_depth_m`).
  f32 dry_depth_m = 0.0f;
  // How far under the bed a dry vertex with no wet neighbour parks, metres (the rim's rule,
  // `k_water_bank_park_m`): the ground's depth test hides it.
  f32 park_m = 0.0f;
  // **What the resolve reads besides** (R273; water-shading.md, "Thin live water on the ground"),
  // words the pool's stage does not read (deform.slang keeps them as `reserved`): the body's
  // instance, its water material's place in the table, the scene's terrain mesh (0xffffffff: none)
  // and, since 2026-12-16, the live area's Manning's n, so a ground pixel finds the body's frame,
  // the sheet its water and its flow's lobe, and the ground test its mesh from the grid alone. The
  // resolve mirrors them in water.slang (`WaterLiveRecord`).
  u32 instance = 0;
  u32 material = 0xffffffffu;
  u32 terrain_mesh = 0xffffffffu;
  // Manning's n of the live area this grid draws, s m^-1/3 (R273, 2026-12-16; water-shading.md,
  // "Thin live water on the ground"): the resolve takes the flow's speed from it for the lobe a
  // running film widens to (`water_live_dropped`). 0 where no area names one, which draws the
  // body's own lobe.
  f32 manning_n = 0.0f;
};
static_assert(sizeof(WaterLiveGrid) == 64);

}  // namespace engine::gfx

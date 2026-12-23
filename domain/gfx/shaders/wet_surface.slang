// **A surface the rain has wet** (roadmap W408; docs/subsystems/materials.md, "A wet surface"; the
// grounding, docs/experiments/wet-surfaces-grounding.md): a wall, a roof, a post. No bindings and no
// entry points. The model is the ground's (wet_ground.slang) and nothing here is a second one: this
// file says which of the ground's two effects a surface takes, by its pores and its metal, and where
// a scene's wetness comes from. domain/gfx/tests/wet_surface_reference.h mirrors the term in double;
// domain/gfx/wet_surface.h holds the records.
#ifndef ENGINE_WET_SURFACE_SLANG
#define ENGINE_WET_SURFACE_SLANG

#include "scene.slang"
#include "wet_ground.slang"

// What a wet surface hands the lighting.
struct WetSurface {
  float3 albedo;
  float roughness;
  // The film's share of `albedo`, whose factor holds a water top's two transmissions
  // (`wet_ground_untop`): what a reader that draws the water over the surface itself takes out.
  float topped;
};

// **The one term**: a dry albedo and roughness at saturation `s`, by the material's open porosity
// and its metallic share.
//
//   - Pores (`porosity` above 0): the ground's darkening, whole where water stands. The damp
//     smoothing is weighed by the same grains' share the darkening is, so a tight stone is barely
//     smoothed and the rule runs on into a sealed one without a step.
//   - Sealed (`porosity` 0): no pores to darken and no grains to smooth. The film alone.
//   - Metal: neither, by its share. The BSDF has one specular lobe, the metal's, and a water film
//     over it would have to stand in for the metal; so a metal is drawn dry (materials.md says so).
//
// s = 0 returns its inputs untouched, so a dry surface is the bytes it was.
WetSurface wet_surface_term(float3 albedo, float roughness, float metallic, float s,
                            float porosity) {
  WetSurface wet;
  wet.albedo = albedo;
  wet.roughness = roughness;
  wet.topped = 0.0;
  if (!(s > 0.0)) return wet;
  const float share = 1.0 - saturate(metallic);
  const float film = wet_ground_film(saturate(s), 0.0);
  const float grains = saturate(porosity / k_wet_porosity_full);
  // The damp grains with no film of their own (-1), then the film over what they left.
  const float damp = wet_ground_roughness(roughness, s * grains, -1.0);
  wet.roughness = lerp(roughness, wet_ground_roughness(damp, 0.0, film), share);
  if (porosity > 0.0) {
    wet.albedo = lerp(albedo, wet_ground_albedo(albedo, s, porosity, 0.0), share);
    wet.topped = film * share;
  }
  return wet;
}

// The same surface **seen under water**, by a ray through a body's surface or by an eye in it:
// `wet` is `wet_surface_term`'s answer and `roughness` the dry one it was given. Water lies on both
// sides of where a film's top would be, so the pores keep their darkening, the film's share of the
// albedo gives its top back (the body's own surface is the top, and is drawn), and nothing is
// glossier than it was dry.
WetSurface wet_surface_under_water(WetSurface wet, float roughness) {
  WetSurface under;
  under.albedo = wet_ground_untop(wet.albedo, wet.topped);
  under.roughness = roughness;
  under.topped = 0.0;
  return under;
}

// ---- where the wetness comes from ---------------------------------------------------------------
//
// The scene's record is the material table's **first** entry, there only where the pipelines are made
// with `k_scene_wet` (material.slang): no cluster names it, and a scene that states no wetness has
// no such entry and none of these reads. Both structs are one table entry long and hold zero at the
// offset of a material's `flags`.

// Mirrors gfx::WetSurfaceRecord.
struct WetSurfaceRecord {
  float wetness;    // the rain's, the scene's one number
  uint first_word;  // the entry the words start at: a float a table row, 1 + its porosity, 0 for none
  uint word_count;
  uint first_band;  // the entry the bands start at
  uint band_count;
  uint pad[6];
  uint no_flags;
  uint rest[20];
};

// Mirrors gfx::WetSurfaceBand: the box of a still body's outline, from the corner of a world cell.
struct WetSurfaceBand {
  int3 cell;
  float level;  // the water's, metres above the cell's corner
  float2 lo;    // x and z
  float2 hi;
  float height;  // metres above the level where the wall is dry
  uint pad[2];
  uint no_flags;
  uint rest[20];
};

// **The shelter**: the share of the rain that reaches a point, metres from the frame's eye. 1
// everywhere: nothing here knows yet what stands over a point. The one place a map of that is asked.
float wet_surface_shelter(float3 from_eye) { return 1.0; }

// The saturation at a point: `in_mesh` in its instance's mesh space, `from_eye` in the frame's. The
// larger of what the rain left and what a body's band lifts; both fill the same pores.
float wet_surface_saturation(uint64_t table, InstanceDesc instance, float3 in_mesh,
                             float3 from_eye) {
  const WetSurfaceRecord record = *(WetSurfaceRecord*)table;
  float s = record.wetness > 0.0 ? record.wetness * wet_surface_shelter(from_eye) : 0.0;
  if (record.band_count == 0u) return s;
  WetSurfaceBand* bands = (WetSurfaceBand*)table + record.first_band;
  const float3 at = instance_cell_point(instance, in_mesh);
  for (uint i = 0u; i < record.band_count; ++i) {
    const WetSurfaceBand band = bands[i];
    // Cells first, in whole numbers, so the point is as fine beside the water wherever that is.
    const float3 p = float3(instance.cell - band.cell) * 64.0 + at;
    if (any(p.xz < band.lo) || any(p.xz > band.hi)) continue;
    s = max(s, wet_ground_fringe(p.y - band.level, band.height));
  }
  return s;
}

// A table row's porosity, or -1 where the scene says nothing of it: a row past the words (a tile's
// mesh, whose rows come later) is one of those.
float wet_surface_porosity(uint64_t table, uint row) {
  const WetSurfaceRecord record = *(WetSurfaceRecord*)table;
  if (row >= record.word_count) return -1.0;
  const float word = ((float*)((WetSurfaceRecord*)table + record.first_word))[row];
  return word >= 1.0 ? word - 1.0 : -1.0;
}

#endif  // ENGINE_WET_SURFACE_SLANG

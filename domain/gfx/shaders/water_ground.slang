// **The ground's wetness at a point, one function for every reader** (roadmap R344;
// docs/water-shading.md, "Thin live water on the ground"): what the scene's shore records and its
// live bodies' states say of a ground point, `water_ground_wetness_of`, and the film's mirror's
// weight, `wet_film_weigh`. No bindings and no entry points, as brdf.slang: the resolve's water
// modules include it (visibility_resolve.slang, whose traced hits call the same function), and the
// reference path tracer's (path_trace_wet.slang), so a wet ground in the two pictures is one reading
// and never a copy of one. Until R344 both stood in visibility_resolve.slang, which this moved them
// out of token for token; the parameter block's type alone became a name.
//
// **What an includer gives**, since each reads its own parameter block and has its own switches:
//  - `WATER_GROUND_PARAMS`, defined before the include: the block's type, `ResolveParams` where it is
//    not said. It has `instances`, `materials`, `eye`, `water_shores`, `water_shore_count`,
//    `water_live`, `water_live_count`, `water_live_flags`, `water_time_s`, `water_tide_phase`,
//    `water_white_tier` and `shadow_flags`, by the resolve's names and meanings;
//  - water.slang and wet_reach.slang, included before it;
//  - the resolve's measurement switches the walk asks: `resolve_water_live()`, `stop_skips()` and
//    `k_stop_water`, `wet_counting()` and the counts it keeps (`g_wet_ground`, `g_wet_boxes`,
//    `g_wet_swashes`, `g_wet_tests`), and `k_water_live_relief`.

#ifndef WATER_GROUND_SLANG
#define WATER_GROUND_SLANG 1

#ifndef WATER_GROUND_PARAMS
#define WATER_GROUND_PARAMS ResolveParams
#endif

// The film's Fresnel over what came back along its mirrored view (`wet_film_mirror`'s second half;
// visibility_resolve.slang says what the film's mirror is): water's F0 at the film's roughness.
float3 wet_film_weigh(float3 reflected, float3 normal, float3 view, float roughness) {
  const float n_dot_v = max(dot(normal, view), 0.0);
  return reflected * brdf_env_specular(float3(k_wet_film_f0), roughness, n_dot_v).x;
}

// **The wet ground's saturation at a pixel** (S99; water.md, "The swash" and "Channels"): what the
// scene's shore records say of a ground pixel — a terrain's material, a terrain tile, or the scene's
// terrain mesh — before its material is sampled: the static band's fringe (S97), the swash's clock
// (S94), or a channel stretch's bank (S99), the wettest of them; the film's weight; the swash's
// foam. A pixel outside every record's bounds pays the bounds test alone, and one that is not
// ground pays nothing.
//
// **The footprint the swash's foam is drawn at is the ground's own** (S102, second pass; water.md,
// "One sheet"): the larger of the position's two screen gradients, which is what the water's pixel
// beside it takes (`water_pixel`), found from the kept triangle the first time a swash asks. Until
// this pass it was the distance over half the rows — the footprint across the view — and at a low
// eye, where a pixel is many times longer along the view than across it, the sheet's foam was a
// crisp lace on the ground's pixels and a grey mean on the mesh's. A traced hit (hit_shade.slang)
// has no kept triangle and gives its own footprint, as it did.
WaterWetGround water_ground_wetness_of(WATER_GROUND_PARAMS* params, ResolveMaterial material,
                                       InstanceDesc instance, float3 position, float footprint,
                                       TriangleFetch tri, ScreenBarycentrics at) {
  WaterWetGround g;
  g.s = 0.0;
  g.film = 0.0;
  g.foam = 0.0;
  g.sheet = 0.0;
  g.body = 0u;
  g.sheet_slope = float2(0.0, 0.0);
  g.sheet_smooth = 1.0;
  g.sheet_dropped = 0.0;
  g.planed = 0.0;
  // **Thin live water** (R273; water.slang, `water_live_wetness`): a ground point inside a live
  // body's rectangle takes the state's depth there, by the same ground test. Only where the scene
  // has a live body (the pipeline's `k_diagnose_water_live`), so every other folds it away.
  if (resolve_water_live() && params->water_live_count != 0 && !stop_skips(k_stop_water)) {
    WaterLiveRecord* grids = (WaterLiveRecord*)params->water_live;
    InstanceDesc* bodies = (InstanceDesc*)params->instances;
    const bool on_ground = (material.flags & k_water_wet_materials) != 0 ||
                           (instance.flags & k_instance_uv_from_corner) != 0 ||
                           instance.terrain != 0 || instance.mesh == grids[0].terrain_mesh;
    // **The ground's relief, carried in its layers' entries** (R273, 2026-12-16, the owner's
    // carrier; behind `renderer.water.live_relief_mm`, off, which alone sets the flag): the largest
    // relief, metres, in the `specular.x` word of the layers the pixel's layered root names, a word
    // no layer reads otherwise. The largest and not the mask's blend: the blend's weights are the
    // material's to find, after this reading (water-shading.md says what that leaves). Only the
    // terrain variant names a layered root; every other module reads none.
    float relief = 0.0;
#ifdef MATERIAL_TERRAIN
    if ((params->water_live_flags & k_water_live_relief) != 0u &&
        (material.flags & k_material_terrain_layers) != 0u) {
      ResolveMaterial* table = (ResolveMaterial*)params->materials;
      const TerrainRecord rec = ((TerrainRecord*)params->materials)[terrain_record_index(material)];
      for (uint l = 0; l < rec.layer_count; ++l)
        relief = max(relief, table[rec.first_layer + l].specular.x);
    }
#endif
    const bool shaded = footprint < 0.0;
    for (uint k = 0; on_ground && k < params->water_live_count; ++k) {
      const WaterLiveRecord r = grids[k];
      const float3 local = position - instance_from_eye(bodies[r.instance], params->eye);
      const float laid = g.sheet;
      g = water_live_wetness(r, local, g, relief);
      // **The flow's own ripples on the ground's sheet** (R274, off; water_live_detail.slang): the
      // body's pixels' beside it, at the footprint they take, so the two stay one surface. A shaded
      // pixel's alone (`tri` is its triangle): a traced hit draws no sheet and the path tracer has
      // no footprint, and both keep the whole variance in the lobe.
      if (k_water_live_detail && shaded && g.sheet > laid) {
        float3 dp_dx;
        float3 dp_dy;
        screen_position_gradients_at(tri, at, dp_dx, dp_dy);
        footprint = max(length(dp_dx), length(dp_dy));  // what a swash below would find
        g.sheet_slope += water_live_detail(g_live_flow, r.cell_m, local.xz, params->water_time_s,
                                           footprint, g.sheet_dropped);
      }
    }
  }
  if (params->water_shore_count == 0 || stop_skips(k_stop_water)) return g;
  WaterShore* shores = (WaterShore*)params->water_shores;
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const bool ground = (material.flags & k_water_wet_materials) != 0 ||
                      (instance.flags & k_instance_uv_from_corner) != 0 || instance.terrain != 0 ||
                      instance.mesh == shores[0].terrain_mesh;
  if (!ground) return g;
  if (wet_counting()) g_wet_ground = true;  // R330
  // Where no record can wet the pixel, what the walk would add: nothing (wet_reach.slang; the
  // constant folds it away unless `renderer.water.wet_reach` is on).
  if (k_water_wet_reach && !water_wet_reach_holds(params, position)) return g;
  uint b = 0;
  for (; b < params->water_shore_count; ++b) {
    const WaterShore shore = shores[b];
    if (water_shore_channel(shore)) break;  // the bodies' records end where the banks' tree starts
    const float3 local = position - instance_from_eye(instances[shore.instance], params->eye);
    if (any(local.xz < shore.lo) || any(local.xz > shore.hi)) continue;
    if (wet_counting()) ++g_wet_boxes;  // R330
    if (!water_swash_on(shore) && !(shore.tide_m > 0.0)) {
      g.s = max(g.s, water_wet_saturation(local.y, shore.wet_m));
      continue;
    }
    // Only where the front and the tide can reach, and the fringe above.
    const float top = max(shore.wet_m, 1.5 * shore.run_up_m) + shore.tide_m;
    if (!(local.y < top) || !(local.y > -shore.tide_m - 1.5 * shore.run_up_m)) continue;
    if (footprint < 0.0) {
      float3 dp_dx;
      float3 dp_dy;
      screen_position_gradients_at(tri, at, dp_dx, dp_dy);
      footprint = max(length(dp_dx), length(dp_dy));
    }
    if (wet_counting()) ++g_wet_swashes;  // R330
    const WaterWetGround here = water_swash_saturation(
        shore, local.xz, local.y, params->water_time_s, params->water_tide_phase, footprint,
        params->water_white_tier);
    g.s = max(g.s, here.s);
    g.film = max(g.film, here.film);
    g.foam = max(g.foam, here.foam);
    g.planed = max(g.planed, here.planed);
    if (here.sheet > g.sheet) {
      g.sheet = here.sheet;
      g.body = here.body;
      g.sheet_slope = here.sheet_slope;
      g.sheet_smooth = here.sheet_smooth;
      g.sheet_dropped = here.sheet_dropped;
    }
  }
  // The channels' banks (gfx::build_bank_tree): depth first, a node missed skips its subtree by
  // its escape index, so a point far from every channel tests the few nodes above it. A record's
  // square and its kind are read first and the rest of it only for a stretch the point is inside:
  // most of a walk is squares missed. `renderer.water.banks` (a measurement switch) skips it.
  if (b < params->water_shore_count && (params->shadow_flags & k_shadow_wet_banks_off) == 0) {
    const float3 local = position - instance_from_eye(instances[shores[b].instance], params->eye);
    // A bank's saturation is at most k_wet_film_from (water_channel_saturation), so a pixel already
    // that wet ends the walk: no stretch can raise it.
    while (b < params->water_shore_count && g.s < k_wet_film_from) {
      const float2 lo = shores[b].lo;
      const float2 hi = shores[b].hi;
      const float4 head = shores[b].stretch_a;
      const bool inside = all(local.xz >= lo) && all(local.xz <= hi);
      if (wet_counting()) {  // R330: a record tested, and a stretch's square the point is inside
        ++g_wet_tests;
        if (inside && head.w >= 0.0) ++g_wet_boxes;
      }
      if (head.w < 0.0) {
        const bool level = local.y >= head.x && local.y <= head.y;
        b = inside && level ? b + 1 : max(shores[b].material, b + 1);
        continue;
      }
      if (inside) g.s = max(g.s, water_channel_saturation(shores[b], local));
      ++b;
    }
  }
  return g;
}

#endif  // WATER_GROUND_SLANG

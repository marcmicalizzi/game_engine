// **What a ray that met the frame's geometry brings back** (docs/subsystems/water.md, "Shading";
// roadmap R129). The nearest surface along a ray against the frame's top-level structure, and that
// surface's radiance towards the ray: its emission, its base colour lit by the sun under one shadow
// ray (or none, as the caller says), and the ambient the resolve would give it.
//
// It is gi_update.slang's bounce (R69 stage 1b) copied rather than shared, because the world-space
// cache's files are R69's and a reflection wants a little more than a bounce: the texture level the
// ray's footprint selects rather than level 0, the BSDF's specular share of the ambient, and the
// cache's own ambient read through `scene_ambient` (which is the harmonics, to the bit, wherever
// the frame has no cache) rather than the bounce's "nothing where the cells are empty". The two
// decode a hit the same way: `hit_visible_entry`, `hit_pair`, `fetch_triangle`, `material_of`, as
// the reference path tracer decodes one.
//
// **The nearest surface, with the shadow rays' masks.** The query traces with the caster bit
// (`k_ray_mask_caster`), so it meets what a shadow ray meets and nothing the caster policy leaves
// untraced, and decides each non-opaque candidate as the shadow rays do — a masked pair by its mask
// at level 0, the opaque proxy's solid clusters, the two-state micromaps, a caster as solid — but
// keeps the nearest rather than the first. So the cone-culled and off-frustum casters, and the
// mirrored run's (renderer's water_reflect.h), are solid to it; the primary rays pass through them
// because they cull non-opaque geometry, which this ray must not. Without the masks bit it forces
// every candidate opaque, as the shadow rays do.
//
// **A terrain hit** (a root material with `k_material_terrain_layers`, only in the terrain modules)
// takes the ground's own material at the hit through `terrain_hit_material` (terrain_material.slang):
// the masks' weights there, at the mip the ray's footprint selects, blending the layers' mean colours
// and roughness — what a far pixel of it reads when the layers' maps are their means (renderer.md,
// "What a far pixel reads") — with the root under a thin cover, the snow's and the beach's responses,
// the porous ground's wetness and, in the water modules, the shore's wet band (S99). Not the
// stochastic sampling or the detail maps, which a reflection rippled by the waves would not show and
// would pay for. Until 2026-11-09 (R129's second step) it took the record's **first** layer's mean
// alone: the means were the cheap half of the rule and the weights the half it skipped, so the
// forest's tan bank reflected as its meadow (the POC's item 24). Every other hit reads its base
// colour at the mip its footprint selects (`k_material_mipped`), no normal map and no ground detail.
//
// Included by water_reflect.slang, inside visibility_resolve.slang with RESOLVE_RAY_SHADOWS and
// RESOLVE_WATER, and by surface_reflect.slang in every other ray-traced module (R71: a smooth
// surface's reflection shades its hit here too, behind `k_scene_reflect`, so a scene with no smooth
// material folds it out). And by water_march.slang in the untraced `_march` water modules (R462),
// for the pixel a march through the frame's depth met: there `SceneHit::geometry` is that pixel's
// scene pair, the two queries below are not compiled, and the sun's shadow at the hit is the
// resolve's own (`shadow_visibility`: the cascaded maps, or none).

// The nearest surface a ray met: the query's committed hit.
struct SceneHit {
  uint instance_id;  // the top-level record's custom index: the scene instance
  uint geometry;     // its geometry index: the visible entry, through `hit_visible_entry`
  uint primitive;
  float2 bary;
  float t;
  // Met in the reflection's far field (R260; surface_reflect.slang, `surface_trace`), whose
  // structure is not the frame's: its sun ray traces the far field or none (`shade_hit`).
  bool far;
  // A reflection's hit the frame holds, on a frame with the far field: its sun ray traces the far
  // field too where the frame's structures let it through (`shade_hit`), since a caster outside
  // every view and past the shell is in no structure of the frame's.
  bool far_shadow;
};

#ifndef RESOLVE_RAY_SHADOWS
// The {instance, cluster} of a pixel's scene pair, and the entry it was drawn as this frame, which
// a deformed instance's pool block is found by: `fs_resolve`'s own decode (R462).
uint2 screen_hit_entry(ResolveParams* params, uint pair, out uint visible_index) {
  visible_index = entry_of_pair(params->pair_entries, pair);
  if (params->pairs != 0) return ((uint2*)params->pairs)[pair];
  return visible_entry(params->visible, visible_index);
}
#else
// The nearest surface along `ray` in top-level structure `scene` under `mask`, with the shadow
// rays' rule for a non-opaque candidate (above). False when the ray met nothing before `ray.TMax`.
bool trace_hit_in(ResolveParams* params, uint scene, uint mask, RayDesc ray, out SceneHit hit) {
  hit.instance_id = 0u;
  hit.geometry = 0u;
  hit.primitive = 0u;
  hit.bary = float2(0.0, 0.0);
  hit.t = 0.0;
  hit.far = false;
  hit.far_shadow = false;
  // R283's diagnostic mask (visibility_resolve.slang): every such ray meets nothing.
  if (diagnosed(k_diagnose_hits)) return false;
  RayQuery<RAY_FLAG_NONE> query;
  const bool masked = (params->shadow_flags & k_shadow_alpha_masks) != 0;
  const uint flags =
      masked ? ((params->shadow_flags & k_shadow_micromap_2state) != 0 ? k_ray_flag_force_omm_2_state
                                                                        : 0u)
             : RAY_FLAG_FORCE_OPAQUE;
  query.TraceRayInline(g_scenes[scene], flags, mask, ray);
  MaskTables masks = no_mask_tables();
  masks.materials = params->materials;
  masks.cluster_materials = params->cluster_materials;
  masks.attributes = params->attributes;
  // The fade's table is the frame's cull's, so only the frame's own structure reads it: the far
  // field is one coarse cut built at the load, whole at every pixel (R438; `ray_fade_keeps`).
  masks.fade = scene == params->scene ? params->fade : uint64_t(0);
  while (query.Proceed()) {
    if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
    bool is_static = false;
    const uint2 entry = hit_pair(
        params->visible, params->instances, params->mesh,
        hit_visible_entry(params->hit_entries, params->instances, query.CandidateGeometryIndex(),
                          query.CandidateInstanceID()),
        query.CandidateInstanceID(), is_static);
    InstanceDesc* instances = (InstanceDesc*)params->instances;
    const InstanceDesc instance = instances[entry.x];
    uint pair = 0u;
    if (params->fade != 0) {
      MeshDesc* meshes = (MeshDesc*)params->fade_meshes;
      pair = pair_of(instance, meshes[instance.mesh], entry.y);
    }
    if (params->shadow_coverage != 0 && entry.y < params->shadow_coverage_count) {
      uint* coverage = (uint*)params->shadow_coverage;
      const uint byte = (coverage[entry.y >> 2] >> ((entry.y & 3u) * 8u)) & 0xffu;
      if (byte >= params->shadow_opaque_coverage) {
        if (ray_fade_keeps(masks, instance, pair, g_fade_pixel)) query.CommitNonOpaqueTriangleHit();
        continue;
      }
    }
    if (candidate_keeps_counted(masks, params->clusters, params->triangles, instance, entry.y,
                                query.CandidatePrimitiveIndex(),
                                query.CandidateTriangleBarycentrics(), pair, g_fade_pixel)) {
      query.CommitNonOpaqueTriangleHit();
    }
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  hit.instance_id = query.CommittedInstanceID();
  hit.geometry = query.CommittedGeometryIndex();
  hit.primitive = query.CommittedPrimitiveIndex();
  hit.bary = query.CommittedTriangleBarycentrics();
  hit.t = query.CommittedRayT();
  return true;
}

// The frame's own structure with the shadow rays' mask: what every reflection, through ray and
// bounce meets.
bool trace_scene_hit(ResolveParams* params, RayDesc ray, out SceneHit hit) {
  return trace_hit_in(params, params->scene, k_ray_mask_caster, ray, hit);
}

// **The reflections' far field, along `ray`** (R260, R276): `far_word`'s structure, whose origin is
// the corner of the eye's cell and not the eye, so the ray's origin is taken there and the caller
// keeps its own ray, which is what a hit is shaded by. **Every ray that meets the far field goes
// through this or `far_sun_blocked`**: one traced against it with the frame's own origin reads it
// up to a cell away from where it stands, and nothing but a picture would say so.
bool trace_far_hit(ResolveParams* params, RayDesc ray, out SceneHit hit) {
  RayDesc from_corner = ray;
  from_corner.Origin = far_field_origin(ray.Origin, params->eye);
  return trace_hit_in(params, params->far_word & 0xffffffu, 0xffu, from_corner, hit);
}

// A far hit's sun ray (R260): blocked by anything of the far field, every candidate opaque, the
// field being the scene's rigid instances at one coarse cut of their own, so a far surface is
// shadowed by its coarse neighbours and never by a finer copy of itself. `t_min`: 0 from a far
// hit; the cut's band (`far_self_m`) from a hit the frame holds, which its own coarse copy may
// stand over by up to the cut's error. `origin` is the frame's, as `trace_far_hit`'s is.
bool far_sun_blocked(ResolveParams* params, float3 origin, float3 direction, float t_min) {
  if (diagnosed(k_diagnose_sun)) return false;  // R283's mask (R316's word): the sun's rays lit
  RayDesc ray;
  ray.Origin = far_field_origin(origin, params->eye);
  ray.Direction = direction;
  ray.TMin = t_min;
  ray.TMax = 1e30;
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(g_scenes[params->far_word & 0xffffffu], RAY_FLAG_NONE, 0xffu, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}
#endif  // RESOLVE_RAY_SHADOWS

// The hemisphere ambient a normal `x` receives before the scene's cache scales it: the sky's
// harmonics, or the stand-in's two halves, as `fs_resolve` takes it.
float3 hit_raw_ambient(ResolveParams* params, SkyParams* sky, bool has_sky, float3 x) {
  if (has_sky) return sky_ambient((SkyFrame*)sky->frame, x);
  const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
  return ambient_radiance(params->sky.rgb, ground, x);
}

// **The lamps at a traced hit** (R347; renderer.md, "What a traced hit is lit by";
// docs/experiments/line-light-grounding.md, stage 3). Bit 24 of the resolve's word
// (`gfx::k_resolve_diagnose_hit_lamps`), set by `renderer.lights.hits` where the resolve traces
// shadows and the scene names a fire or a lamp; without it every caller's branch folds away at the
// driver's compile. Read by the reflection's hit (`shade_hit`, below) and the bounce's
// (gi_update.slang, `gi_bounce`), which both include this file inside visibility_resolve.slang.
static const uint k_diagnose_hit_lamps = 16777216u;
// The run-time word in `light_cap_rays`' upper half (visibility_resolve.h, `k_hit_lamps_*`).
static const uint k_hit_lamps_on = 16777216u;  // bit 24 of the word, not of the constant
static const uint k_hit_lamps_shadowed = 33554432u;

bool hit_lamps_compiled() { return (k_resolve_diagnose & k_diagnose_hit_lamps) != 0u; }

// The frame's world clock's bits, a part of the lamp's choice's seed: the word the C++ fills with
// `water_time_s` in every module, which the modules without the water name `display_pad` so that
// their bytes stay what they were (visibility_resolve.slang, RESOLVE_WATER).
#ifdef RESOLVE_WATER
uint hit_lamps_clock(ResolveParams* params) { return asuint(params->water_time_s); }
#else
uint hit_lamps_clock(ResolveParams* params) { return params->display_pad; }
#endif

// engine-credit: hash-prospector
uint hit_lamps_hash(uint x) {  // a 32-bit integer mix (Wellons' lowbias32)
  x ^= x >> 16u;
  x *= 0x7feb352du;
  x ^= x >> 15u;
  x *= 0x846ca68bu;
  x ^= x >> 16u;
  return x;
}

// The direct light of the frame's fires and lamps at a hit: the point asks the light grid with its
// own position (`light_walk_begin`, as the resolve's pixel does), skips the array's leading lights
// — the stand-in's two orbiting point lights or a sky's moon, which no hit was ever lit by (before
// R347 a hit read no light of the array at all) and which this row does not add: it adds the
// scene's fires and lamps, so a stand-in scene's hits still lack the two orbiting lights and a
// sky's night hits the moon's direct light — and
// adds each light's term through the resolve's own `light_sample` and BSDF, so a lamp's falloff,
// cone and colour are the resolve's to the formula. **A tube (R333) joins here**: its sample would
// be `light_sample`'s, a line's closest point and its solid angle, and nothing below would change.
// With `trace` and the shadowed word, one shadow ray toward **one lamp chosen by its unshadowed light
// at the hit** (a one-pass weighted reservoir, probability w_j / W with w the term's luminance), and
// the estimate S − (1 − v_j) L_j W / w_j: its mean over the choice is Σ v_i L_i, the shadowed sum,
// exactly; every lamp seen, or one lamp alone, is the sum itself with no variance. Where lamps of
// different colours reach one hit the estimate's channel may go below zero and is clamped there
// (a bias that only those hits carry). `bias` is the hit's own ray offset; `seed` varies per hit.
// The choice's frame part is the word's six bits of the frame's index and the params' own clocks:
// the world clock as the water reads it (`water_time_s`) and the cache's step (`gi_frame`), so a
// still camera's mean keeps improving past 64 frames wherever the world's clock runs or the bounce
// steps; with both held (`--time-rate 0` and no bounce) the period is the six bits', 64 frames.
// The measurement sweep's light-shadow term (R316, `stop_skips`) leaves this ray out as the
// resolve's own lamp rays: the sum is then the unshadowed one.
// `coat` is the clear coat over the hit's surface (R469), `brdf_coat_none` where it has none.
// `footprint_m` is how wide the ray stands at the hit, metres: a lamp's picture (R459) is filtered
// over that much of the surface both ways, and nothing else reads it.
float3 hit_lamps(ResolveParams* params, BrdfSurface surface, BrdfCoat coat, float3 position,
                 float3 geometric, bool foliage, float transmit, float spread, float bias,
                 bool trace, uint seed, float footprint_m) {
  const uint word = params->light_cap_rays;
  if ((word & k_hit_lamps_on) == 0u) return float3(0.0);
  const uint first = (word >> 16u) & 255u;
  const bool shadowed =
      trace && (word & k_hit_lamps_shadowed) != 0u && !stop_skips(k_stop_light_shadows);
  ResolveLight* lights = (ResolveLight*)params->lights;
  LightWalk walk = light_walk_begin(
      params->light_grid != 0 ? params->lights + uint64_t(params->light_grid) : uint64_t(0),
      params->light_count, position);
  uint state = hit_lamps_hash(seed ^ hit_lamps_hash((word >> 26u) * 0x9e3779b9u ^
                                                    hit_lamps_clock(params) ^
                                                    hit_lamps_hash(params->gi_frame)));
  float3 sum = float3(0.0);
  float total = 0.0;
  float chosen_w = 0.0;
  float3 chosen_lit = float3(0.0);
  float3 chosen_dir = float3(0.0, 1.0, 0.0);
  float chosen_t = 0.0;
  float3 across = float3(0.0);
  float3 along = float3(0.0);
  if (k_scene_lamp_pictures) {  // R459: two steps of the footprint on the surface's plane
    web_axis_basis(geometric, across, along);
    across *= footprint_m;
    along *= footprint_m;
  }
  uint i;
  while (light_walk_next(walk, i)) {
    if (i < first || lights[i].direction_type.w >= 1.5) continue;
    float3 dir;
    float3 radiance;
    float dist;
    if (!light_sample(lights[i], light_ask(params->lights, i, across, along), position, dir,
                      radiance, dist)) {
      continue;
    }
    if (foliage ? !brdf_foliage_lights(surface, dir, transmit, spread)
                : dot(surface.normal, dir) <= 0.0) {
      continue;
    }
    float3 lit = foliage ? brdf_foliage_direct(surface, dir, radiance, transmit, spread)
                         : brdf_direct(surface, dir, radiance);
    if (k_scene_coat && coat.weight > 0.0) lit = brdf_coat_over(coat, surface, dir, radiance, lit);
    sum += lit;
    if (!shadowed) continue;
#ifdef RESOLVE_RAY_SHADOWS
    // R464: a light that casts no shadow is in the sum and never the one the ray is asked toward:
    // the choice is over the others, and the estimate's mean is still each light's own answer.
    if (!light_casts(lights[i].spot.z)) continue;
#endif
    const float w = dot(lit, float3(0.2126, 0.7152, 0.0722));
    if (!(w > 0.0)) continue;
    total += w;
    state = hit_lamps_hash(state + i);
    if (float(state >> 8u) * (1.0 / 16777216.0) * total < w) {
      chosen_w = w;
      chosen_lit = lit;
      chosen_dir = dir;
      chosen_t = dist - bias - lights[i].spot.z;  // short of the globe, as the resolve's
    }
  }
  if (chosen_w <= 0.0) return sum;
  const float3 side = foliage ? ray_side(geometric, chosen_dir) : geometric;
  if (!shadow_ray_blocked(params, k_shadow_lights, position + side * bias, chosen_dir, chosen_t))
    return sum;
  return max(sum - chosen_lit * (total / chosen_w), float3(0.0));
}

// **The least a hit's width in UV is** (roadmap W445; docs/subsystems/texture.md, "Stage 1: the
// bound, built", item 6; `renderer.textures.hit_floor`, off). The width below is the root of the
// triangle's UV area over its area: 0 where its UVs lie on a line, so such a hit reads level 0 at
// any distance. The texture bound's density for that triangle is not 0
// (`texture::LeastDensity::anisotropic`: a sixteenth of the root mean square of the two singular
// values), so a hit has to ask for no finer than that density does. Unset, the test folds out and a
// hit reads what it read. gfx::k_spec_hit_density_floor
[vk::constant_id(445)] const bool k_hit_density_floor = false;
// 1 / (2 * 16^2): `texture::k_sampler_max_anisotropy`, squared, and the mean of two squares.
static const float k_hit_density_share = 1.0 / 512.0;

// The squared stretch of one edge, its UV length over its length: 0 for one of no length.
// texel_density.cpp's `edge_stretch2`.
float hit_edge_stretch2(float3 edge, float2 uv) {
  const float length2 = dot(edge, edge);
  return length2 > 0.0 ? dot(uv, uv) / length2 : 0.0;
}

// Lengthens the two UV derivatives of a hit to the floor above, each along its own direction; one
// already as long is left to the bit. `e1` and `e2` are the triangle's UV edges as stored.
//
// **The expression is the density's, term for term** (texel_density.cpp, `anisotropic_density`),
// and in its frame: the mesh's own corners over the instance's largest axis scale, as the bound
// takes its density, so how far the eye is has no part in the rounding. A triangle the grid closes
// is met by a ray, and its area here is a rounding, over 0 or not as it falls (a driver may fuse
// the cross product): its edges' stretch is what the density counts it at, and no rounding takes
// the floor under that. With all three corners on one place it has no edge and is in no density: a
// whole repeat across, a level always held. UVs on one point are left as they are, at level 0,
// which the density says too.
void hit_density_floor(ResolveMaterial material, InstanceDesc instance, TriangleFetch tri,
                       float2 e1, float2 e2, float footprint_m, inout float2 duv_dx,
                       inout float2 duv_dy) {
  const float2 h1 = material_duv(material, e1 * material.uv_scale);
  const float2 h2 = material_duv(material, e2 * material.uv_scale);
  if (all(h1 == float2(0.0, 0.0)) && all(h2 == float2(0.0, 0.0))) return;
  const float3 a = tri.in_mesh[1] - tri.in_mesh[0];
  const float3 b = tri.in_mesh[2] - tri.in_mesh[0];
  float least = 1.0;
  if (any(a != float3(0.0, 0.0, 0.0)) || any(b != float3(0.0, 0.0, 0.0))) {
    const float3 normal = cross(a, b);
    const float area2 = dot(normal, normal);
    const float3 u = h1.x * b - h2.x * a;
    const float3 v = h1.y * b - h2.y * a;
    float mean2 = area2 > 0.0 ? (dot(u, u) + dot(v, v)) / area2 : 0.0;
    mean2 = max(mean2, hit_edge_stretch2(a, h1));
    mean2 = max(mean2, hit_edge_stretch2(b, h2));
    mean2 = max(mean2, hit_edge_stretch2(b - a, h2 - h1));
    least = footprint_m * sqrt(mean2 * k_hit_density_share) / instance.scale_max;
  }
  const float2 along_u = material_duv(material, float2(1.0, 0.0));
  const float2 along_v = material_duv(material, float2(0.0, 1.0));
  const float su = length(along_u);
  const float sv = length(along_v);
  if (length(duv_dx) < least) duv_dx = (su > 0.0 ? along_u / su : float2(1.0, 0.0)) * least;
  if (length(duv_dy) < least) duv_dy = (sv > 0.0 ? along_v / sv : float2(0.0, 1.0)) * least;
}

// The hit's radiance towards the ray's origin (above). `footprint_m` is the ray's width at the hit,
// metres, which picks the base colour's mip; `shadow` asks one shadow ray towards the sun from the
// hit, and without it the sun reaches the hit unshadowed (the caller's half rate). `lite` (R325's
// shortcut, water_reflect.slang; 0 from every other caller, where it folds away) shades it by
// fewer terms, a bit a half since R329: `k_hit_lite_root`, the ground's root material at the mesh's
// UV instead of the layers' blend and the shore's wet band; `k_hit_lite_ambient`, the hemisphere's
// harmonics without the bounce's cache or a crown's prior.
static const uint k_hit_lite_ambient = 1u;
static const uint k_hit_lite_root = 2u;
float3 shade_hit(ResolveParams* params, RayDesc ray, SceneHit hit, float footprint_m, bool shadow,
                 uint lite) {
  return hit_radiance(params, ray, hit, footprint_m, shadow, lite);
}

// R572, a measure: with RESOLVE_HIT_SHADE_CALL it is kept a function and called, where every
// caller's copy was written out. Every module that shades a hit defines it but the default one,
// visibility_resolve_rt.slang, which is the bytes it was. **Its one caller is `shade_hit`**: called
// from the water's text and from the smooth surface's, slangc wrote it twice, the same instructions.
#ifdef RESOLVE_HIT_SHADE_CALL
[noinline]
#endif
float3 hit_radiance(ResolveParams* params, RayDesc ray, SceneHit hit, float footprint_m,
                    bool shadow, uint lite) {
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
#ifdef RESOLVE_RAY_SHADOWS
  const uint visible_index =
      hit_visible_entry(params->hit_entries, params->instances, hit.geometry, hit.instance_id);
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               hit.instance_id, is_static);
#else
  uint visible_index;
  const uint2 entry = screen_hit_entry(params, hit.geometry, visible_index);  // R462
#endif
  const InstanceDesc instance = instances[entry.x];
  const TriangleFetch tri =
      fetch_triangle(geo, instance, visible_index, entry.y, hit.primitive & 0xff);
  const Surface surf = surface_at(geo, instance, tri,
                                  float3(1.0 - hit.bary.x - hit.bary.y, hit.bary.x, hit.bary.y),
                                  ray.Origin);
  ResolveMaterial material = tinted_material_of(geo, instance, entry.y);  // R261
  float3 albedo = float3(0.0);
  float roughness = 1.0;
  float metallic = 0.0;
  float3 emissive = float3(0.0);
  bool sampled_here = true;
#ifdef MATERIAL_TERRAIN
  // W409: a puddle at the hit. Zero, and folded out, without the scene's constant.
  StandingWater pool = (StandingWater)0;
  if ((material.flags & k_material_terrain_layers) != 0 && (lite & k_hit_lite_root) == 0u) {
    // The shore's wet band (S99) where the bank meets the water, as the resolve finds it for a
    // ground pixel: the first thing a reflection of a shore shows. Only in the water modules, which
    // are the ones that hold the scene's shore records.
    float shore_s = 0.0;
    float shore_film = 0.0;
#ifdef RESOLVE_WATER
    const WaterWetGround wet =
        water_ground_wetness(params, material, instance, surf.position, footprint_m);
    shore_s = wet.s;
    shore_film = (params->shadow_flags & k_shadow_wet_film_off) != 0 ? -1.0 : wet.film;
#endif
    if (k_scene_standing_water) {
      pool = standing_water_at(geo, material, surf.position);
      if ((params->shadow_flags & k_shadow_wet_film_off) != 0) shore_film = -1.0;
      standing_water_wet(pool, shore_s, shore_film);
      if (shore_film < 0.0) pool.cover = 0.0;
    }
    MaterialSample ground;
    if (terrain_hit_material(geo, material, surf.position, footprint_m, ground, shore_s,
                             shore_film)) {
      albedo = ground.albedo;
      roughness = ground.roughness;
      metallic = ground.metallic;
      emissive = float3(0.0);
      sampled_here = false;
    }
  }
#endif
  if (sampled_here) {
    const float2 surface_uv =
        surf.uv + terrain_uv_offset(instance, params->terrain_uv_x0_mm, params->terrain_uv_z0_mm,
                                    params->terrain_uv_per_mm);
    const float2 uv = material_uv(material, surface_uv * material.uv_scale);
    // The mip the ray's footprint selects: the triangle's UV per metre (the square root of its UV
    // area over its area) times the footprint, along both axes, as a pixel that wide would.
    float2 duv_dx = float2(0.0, 0.0);
    float2 duv_dy = float2(0.0, 0.0);
    if ((material.flags & k_material_mipped) != 0 && geo.attributes != 0) {
      VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
      const float2 t0 = decode_half2(attributes[tri.local[0]].uv_half2);
      const float2 e1 = decode_half2(attributes[tri.local[1]].uv_half2) - t0;
      const float2 e2 = decode_half2(attributes[tri.local[2]].uv_half2) - t0;
      const float area_uv = abs(e1.x * e2.y - e1.y * e2.x);
      const float area_m = length(cross(tri.p[1] - tri.p[0], tri.p[2] - tri.p[0]));
      const float width = footprint_m * sqrt(area_uv / max(area_m, 1e-12));
      duv_dx = material_duv(material, float2(width, 0.0) * material.uv_scale);
      duv_dy = material_duv(material, float2(0.0, width) * material.uv_scale);
      if (k_hit_density_floor)
        hit_density_floor(material, instance, tri, e1, e2, footprint_m, duv_dx, duv_dy);
    }
    // R236: a projected material on its planes, at the ray's footprint in tiles.
    MaterialSample sampled;
    if (material_projected(material)) {
      Projection projection = project_surface(
          instance, material, tri, float3(1.0 - hit.bary.x - hit.bary.y, hit.bary.x, hit.bary.y),
          surf.normal);
      projection.width = projection_footprint(projection, instance, footprint_m, material.uv_scale);
      sampled = sample_material_projected(material, projection, true);
    } else {
      sampled = sample_material_grad(material, uv, duv_dx, duv_dy);
    }
    albedo = sampled.albedo;
    // R244: as the resolve multiplies it.
    if (k_scene_vertex_color)
      albedo *= vertex_color_tint(
          geo, instance, tri, float3(1.0 - hit.bary.x - hit.bary.y, hit.bary.x, hit.bary.y));
    roughness = sampled.roughness;
    metallic = sampled.metallic;
    emissive = sampled.emissive;
  }
  float3 n = surf.normal;
  if (dot(n, surf.geometric) < 0.0) n = -n;
  // R467: the decals over the hit, at the footprint its own textures were read at, and under what
  // wets or covers it, as the resolve orders them.
  if (k_scene_decals != 0u && (material.flags & k_material_water) == 0u) {
    decals_at_hit(params->lights, params->materials, surf.position, n, footprint_m, albedo,
                  roughness, metallic);
  }
  if (k_scene_wet && sampled_here) {  // W408: as the resolve wets it
    const WetSurface wet = wet_surface_of(
        geo, instance, entry.y, tri, float3(1.0 - hit.bary.x - hit.bary.y, hit.bary.x, hit.bary.y),
        surf.position, albedo, roughness, metallic);
    albedo = wet.albedo;
    roughness = wet.roughness;
  }
#ifdef MATERIAL_TERRAIN
  if (k_scene_standing_water)
    standing_water_lay(pool, standing_water_rings(geo, surf.position, pool), n, roughness, metallic);
  // W410: the snow the resolve lays on the same surface, by the layer's means as the ground's is
  // here. The hit's normal stays the vertices', as it is for every material.
  if (k_scene_snow) {
    SnowSurface laid;
    laid.albedo = albedo;
    laid.roughness = roughness;
    laid.metallic = metallic;
    laid.emissive = emissive;
    laid.normal = n;
    const float snow = snow_on_surface<k_snow_read_hit>(
        geo, snow_material_row(geo, instance, entry.y), material.flags, 1.0, surf.position,
        surf.normal, surf.geometric, float3(footprint_m, 0.0, 0.0), float3(0.0), hit.t, true, 0.0,
        laid);
    albedo = laid.albedo;
    roughness = laid.roughness;
    metallic = laid.metallic;
    emissive = laid.emissive;
    snow_fade_material(material, snow);
  }
#endif
  BrdfSurface surface;
  surface.albedo = albedo;
  surface.normal = n;
  surface.view = -ray.Direction;
  surface.roughness = roughness;
  surface.metallic = metallic;
  surface.specular = material_specular(material);  // R234, as the resolve reads it
#ifdef MATERIAL_TERRAIN
  if (k_scene_standing_water) surface.specular = standing_water_specular(pool, surface.specular);
#endif
  surface.diffuse_keep = material_diffuse_keep(material);  // R235: whole at a hit, but for R270's
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0;
  float3 light = emissive;
  // R469: the clear coat over the hit's surface, as the resolve builds it, with no pixel to widen it.
  const BrdfCoat coat = material_coat(material, n, surf.geometric, surface.view, 0.0);
  if (k_scene_coat && coat.weight > 0.0) light *= 1.0 - coat.share;
  const float3 sun_dir = params->sun.xyz;
  // Foliage optics (R164; brdf.slang, "foliage"): the sun from behind the sheet too, its ray from
  // the light's side of the plane, as the resolve takes it.
  const bool foliage = material_is_foliage(material);
  const float transmit = foliage ? material_foliage_transmit(material) : 0.0;
  const float spread = foliage ? material_foliage_spread(material) : 0.0;
  if (foliage ? brdf_foliage_lights(surface, sun_dir, transmit, spread) : dot(n, sun_dir) > 0.0) {
    bool blocked = false;
#ifndef RESOLVE_RAY_SHADOWS
    // R462: what the resolve's own pixel takes, a share and not a yes or no.
    float share = 1.0;
    if (shadow) {
      const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
      const float3 side = foliage ? ray_side(surf.geometric, sun_dir) : surf.geometric;
      share = shadow_visibility(params, k_shadow_sun, 0u, surf.position, side, bias, sun_dir, 1e30);
      blocked = !(share > 0.0);
    }
#else
    if (shadow) {
      const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
      const float3 side = foliage ? ray_side(surf.geometric, sun_dir) : surf.geometric;
      // A far hit (R260) is shadowed by the far field where the frame asks it to be, and by
      // nothing otherwise: the frame's structures hold a finer copy of it, or none.
      if (hit.far) {
        blocked = (params->far_word & 0x80000000u) != 0u &&
                  far_sun_blocked(params, surf.position + side * bias, sun_dir, 0.0);
      } else {
        blocked =
            shadow_ray_blocked(params, k_shadow_sun, surf.position + side * bias, sun_dir, 1e30);
        // A reflection's hit the frame holds (R260's mend, reflection-reach.md "The far field"):
        // a plaza in view is in the frame's structures, the tower behind the eye that shades it
        // is not, so with the far field its sun ray goes on against the far field past the band.
        if (!blocked && hit.far_shadow && (params->far_word & 0x80000000u) != 0u) {
          blocked = far_sun_blocked(params, surf.position + side * bias, sun_dir,
                                    params->far_self_m);
        }
      }
    }
#endif
    if (!blocked) {
      float3 sun = float3(params->sun.w);
      if (has_sky) sun = sky_light_at(sky, surf.position, sun_dir, sky->sun_illuminance.rgb);
#ifndef RESOLVE_RAY_SHADOWS
      sun *= share;
#endif
      float3 lit = foliage ? brdf_foliage_direct(surface, sun_dir, sun, transmit, spread)
                           : brdf_direct(surface, sun_dir, sun);
      if (k_scene_coat && coat.weight > 0.0) lit = brdf_coat_over(coat, surface, sun_dir, sun, lit);
      light += lit;
    }
  }
  // R347: the fires and lamps reaching the hit, their one ray at the caller's rate (`shadow`) and
  // none at a far hit, whose structure is not the frame's.
  if (hit_lamps_compiled()) {
    const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
    const uint seed = hit_lamps_hash(g_fade_pixel.x * 0x8da6b343u ^ g_fade_pixel.y * 0xd8163841u);
    light += hit_lamps(params, surface, coat, surf.position, surf.geometric, foliage, transmit,
                       spread, bias, shadow && !hit.far, seed, footprint_m);
  }
  // The ambient the resolve would give this surface: the sky's harmonics (or the stand-in's
  // hemisphere), through the world-space cache where the frame reads one.
  float3 ambient = hit_raw_ambient(params, sky, has_sky, n);
  const float3 raw_front = ambient;
  // Foliage reads its tree's own shade as a prior, as the resolve does (R69 stage 7).
  float crown = -1.0;
  const bool ambient_full = (lite & k_hit_lite_ambient) == 0u;
  if ((material.flags & k_material_masked) != 0u && ambient_full) {
    crown = gi_crown_prior(params->gi_crowns, params->gi_crown_count, instance, params->eye,
                           surf.position, n);
  }
  if (ambient_full) {
    ambient = scene_ambient(params->gi_cells, params->gi_flags, params->gi_count,
                            params->gi_cell_scale, params->eye, surf.position,
                            length(surf.position - params->camera.xyz), n, ambient,
                            scene_ambient_hit_seed(g_fade_pixel, params->gi_frame, entry,
                                                   hit.primitive & 0xff),
                            crown);
  }
  const float n_dot_v = max(dot(n, surface.view), 0.0);
  const float3 specular = brdf_env_specular_of(surface, n_dot_v);
  const float3 env_albedo = brdf_env_albedo(surface, n_dot_v);
  if (foliage) {
    // Foliage's ambient as the resolve takes it (R164-3, review B7; brdf.slang,
    // `brdf_foliage_ambient`): the hemisphere the sheet's back sees through the transmittance and
    // the sphere's share over the view's two directions, each scaled by what the scene let through
    // of the front's, so a leaf in the water's reflection is the leaf on the screen.
    const float3 gain =
        select(raw_front > float3(1e-9), ambient / max(raw_front, float3(1e-9)), float3(1.0));
    const float3 diffuse = brdf_foliage_ambient(
        ambient, gain * hit_raw_ambient(params, sky, has_sky, -n),
        gain * hit_raw_ambient(params, sky, has_sky, surface.view),
        gain * hit_raw_ambient(params, sky, has_sky, -surface.view),
        brdf_foliage_share(albedo, transmit), spread);
    light += diffuse * (env_albedo * (1.0 - metallic)) + ambient * specular;
    return light;
  }
  float3 indirect = ambient * (env_albedo * (1.0 - metallic) + specular);
  if (k_scene_coat && coat.weight > 0.0) indirect = brdf_coat_ambient(coat, indirect, ambient);
  light += indirect;
  return light;
}

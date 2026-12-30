// **Indirect light: the world-space cache's passes** (docs/subsystems/renderer.md, "Indirect light:
// the world-space cache"; roadmap R69 stage 1; gi_cache.h has the layout and the rules).
//
// Two entry points, both reading a view's own resolve block (`ResolveParams`), so they see the
// frame exactly as the resolve will:
//
//   - `gi_sample_main`, a thread per sampled pixel: one pixel in every `gi_stride` of the view's
//     visibility region, at an offset that turns with the frame, so every pixel is sampled once in
//     `gi_stride` frames. The pixel is decoded and reconstructed as fs_resolve does it, its cell
//     found at its level and at the next coarser one (inserted where missing), and one
//     cosine-weighted ray traced from it against the frame's top-level structure — the shadow
//     rays' own query (`shadow_ray_blocked`, this file includes the resolve's source), so the same
//     masks, micromaps and caster bit. A ray that escapes carries the environment in its direction
//     (`sky_environment`: the sky-view table above the horizon, the ground the sky's frame lights
//     below it — what the reference tracer's escaped rays see), one that hits carries nothing
//     (stage 1a: the sky's visibility; the bounce is 1b's). What is added is that radiance's ratio
//     to the luminance of the harmonics at the pixel's normal, in fixed point, to both cells' sums
//     for this frame.
//   - `gi_fold_main`, a thread per cell: the frame's sum into the running mean, and an old cell
//     freed (`k_gi_step_reset` clears them all, the cache's first step).
//
// **Why one pass touches and traces.** A separate trace pass over a list of the frame's touched
// cells would trace from one representative pixel per cell, and which pixel wins a cell's slot in
// the list is the order threads reach an atomic — the picture would depend on it. Tracing from
// every sampled pixel and adding integers instead makes a cell's sum the same whatever the order.

#define RESOLVE_RAY_SHADOWS 1
// The resolve's two entry points are left out, as for the half pass (resolve_half_sun.slang).
#define RESOLVE_HALF_PASS 1
// The frame's steps (stage 5): this module's push block carries which one a dispatch is.
#define RESOLVE_GI_STEP 1
#include "visibility_resolve.slang"
#include "sampling.slang"
// Stage 4's samples round the eye find their surface with the reflection's traversal
// (`trace_scene_hit`, R129's file: called, never edited here).
#include "hit_shade.slang"
// R171's fifth leg: where a coarse cell's light comes from, and the directions drawn from it.
#include "gi_guide.slang"

// **The frame's steps** (gfx::GiStepPush; renderer.md, "Indirect light", "Stage 5"). A frame
// records one sample pass and one fold, or — its first frame, and a frame whose eye jumped —
// several pairs against the same visibility buffer and structures before the resolve reads: the
// pre-roll, so the first picture after a load or a cut is lit by a cache that has already had its
// samples. Each step is a frame of the cache's own clock: `gi_now` is the count its pixel offsets,
// its directions, its seeds and its stamps turn with.
static const uint k_gi_step_reset = 1u;  // the fold clears every cell and the header
static const uint k_gi_step_count = 2u;  // the fold counts what it keeps (the frame's last step)
// gfx::k_gi_step_hold (R171's fifth leg): the memory holds at today's history in this fold.
static const uint k_gi_step_hold = 4u;
static const uint k_gi_step_bounce_mask = 8u;  // gfx::k_gi_step_bounce_mask (G268)
static const uint k_gi_step_tiles = 16u;       // gfx::k_gi_step_tiles (R561)
static const uint k_gi_ray_mask_bounce = 4u;   // gfx::k_ray_mask_bounce
// gfx::k_gi_stat_let_go, k_gi_stat_followed, k_gi_stat_guided: the header's last three words.
static const uint k_gi_stat_let_go = 13u;
static const uint k_gi_stat_followed = 14u;
static const uint k_gi_stat_guided = 15u;
uint gi_now(ResolveParams* params) { return params->gi_frame + g_push.gi_step; }

// **What says that the frame traces** (R450): either light's bit, for a frame whose sun reaches
// nothing asks no ray of it (`k_shadow_sun` clear) and still has a sky and lamps to bounce.
// Wherever this pass runs, the renderer sets both or neither before that. The sky's own visibility
// ray asks with the two together, which `shadow_ray_blocked` takes for the sun's in this file's
// modules alone.
static const uint k_gi_traced = k_shadow_sun | k_shadow_lights;

// **The sample pass with its terms out** (R431; gfx::k_spec_gi_sample_diagnose, the bits
// gfx::k_gi_diagnose_*; docs/experiments/frame-waits-on-the-card.md §20). A measurement and a wrong
// picture by design. 0 unless a pipeline is given it, and then every test below is a constant the
// driver folds. The tests stand in this file, round the calls, and in no file the resolve includes.
[vk::constant_id(431)] const uint k_gi_sample_diagnose = 0u;
static const uint k_gi_out_shading = 1u;
static const uint k_gi_out_material = 2u;
static const uint k_gi_out_sun = 4u;
static const uint k_gi_out_read = 8u;
static const uint k_gi_out_shell = 16u;
// Not a term out: the hit reads the cache by one probe a level (R562, `gi_read_one`;
// `renderer.gi.hit_read_one`, off; gfx::k_gi_sample_read_one). In the constant for the constant's
// reason: the walk it replaces leaves the program.
static const uint k_gi_hit_read_one = 32u;
bool gi_term_out(uint bit) { return (k_gi_sample_diagnose & bit) != 0u; }
// The shell's test, for gi_split.slang too: the word is read in this file alone.
bool gi_shell_in() { return !gi_term_out(k_gi_out_shell); }

// **A hit with no stored light asks the sky** (R586, `renderer.gi.hit_sky_ray`, off;
// gfx::k_spec_gi_hit_sky_ray; `gi_hit_sky`, below). A constant of its own and no bit of the word
// above, which is a measurement's. False unless a pipeline is given it, and then its test in
// `gi_shade_hit` is a constant the driver folds.
[vk::constant_id(586)] const bool k_gi_hit_sky_ray = false;
// The rays it casts, counted in the block behind the guides (gfx::GiHitListHeader::sky_rays).
static const uint k_gi_list_sky_rays = 7u;

// **A hit's read starts coarser, by its ray's length** (R588, `renderer.gi.hit_coarse_start`, off;
// gfx::k_spec_gi_hit_coarse_start). Given and folded as the constant above.
[vk::constant_id(588)] const bool k_gi_hit_coarse_start = false;

// The levels a hit `t` metres along its ray leaves out of its read, from its own of `level`: up to
// the coarsest whose cell is no wider than `k_gi_hit_coarse_share` of the ray, one level of `levels`
// always left (gfx::gi_hit_levels_up, whose text this is).
static const float k_gi_hit_coarse_share = 0.25;
uint gi_hit_levels_up(float t, uint level, uint levels) {
  const float wide = t * k_gi_hit_coarse_share;
  uint up = 0u;
  while (up + 1u < levels && wide >= k_gi_cell_min_m * float(2u << (level + up))) ++up;
  return up;
}

// The block behind the guides in the cache's own buffer: the first view's list of hits
// (gi_split.slang), or, with the hit's sky ray and no list, its head alone. There is none without
// either, and then nothing asks for it.
uint* gi_first_list(ResolveParams* params) {
  const uint guides = (gi_shell_word(params) & k_gi_guide) != 0u
                          ? gi_guide_count(params->gi_count) * k_gi_guide_bytes
                          : 0u;
  return (uint*)(gi_guides(params->gi_cells, params->gi_count) + uint64_t(guides));
}

// What a ray brings back with its shading out, in parts of the harmonics its sample is a ratio to:
// all of them where it escapes, a half where it hits, a quarter where it hits within
// `k_gi_open_near_m`. Three values and not one, because a program whose result does not depend on
// the ray need not trace it: the first two keep the traversal, and the hit's distance keeps it to
// the nearest surface, where whether it hit at all could be answered by any.
static const float k_gi_out_escaped = 1.0;
static const float k_gi_out_hit = 0.5;
static const float k_gi_out_near = 0.25;

// The surface every hit has with its material out: a mid grey, rough and dull, with no light of
// its own. Not a measured surface; its one job is to keep the lighting's arithmetic alive.
MaterialSample gi_grey_sample() {
  MaterialSample grey;
  grey.albedo = float3(0.5);
  grey.roughness = 0.8;
  grey.metallic = 0.0;
  grey.emissive = float3(0.0);
  grey.detail_mask = 1.0;
  grey.normal_filter = false;
  return grey;
}

// The environment along `dir`: what an escaped ray carries.
float3 gi_environment(ResolveParams* params, float3 dir) {
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    return sky_environment(sky, (SkyFrame*)sky->frame, dir);
  }
  const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
  return environment_radiance(params->sky.rgb, ground, dir);
}

// The ambient the resolve would take at `n` without the cache: the harmonics' luminance is the
// scale every sample is a ratio to.
float3 gi_harmonics(ResolveParams* params, float3 n) {
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    return sky_ambient((SkyFrame*)sky->frame, n);
  }
  const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
  return ambient_radiance(params->sky.rgb, ground, n);
}

// **Stage 7: a surface's crown prior** (gi_cache.slang, `gi_crown_prior`): positive for foliage —
// an alpha-tested material on a mesh that has a crown — and negative for anything else, which
// keeps the faces and the ladder it had.
float gi_surface_crown(ResolveParams* params, ResolveMaterial material, InstanceDesc instance,
                       float3 position, float3 normal) {
  if (params->gi_crowns == 0 || (material.flags & k_material_masked) == 0u) return -1.0;
  return gi_crown_prior(params->gi_crowns, params->gi_crown_count, instance, params->eye, position,
                        normal);
}

// A cell's slot, or none where it is not there **or holds no folded sample**: whether a cell one of
// this step's rays made stands when a hit asks is the threads' order, so it is no cell to the read
// below, as it is none to the full read (`gi_read_level`).
uint gi_find_folded(ResolveParams* params, uint64_t hash) {
  const uint slot = gi_find(params->gi_cells, params->gi_count, hash);
  return gi_samples(params->gi_cells, params->gi_count, slot) == 0u ? k_gi_no_slot : slot;
}

// **A hit's read of the cache by one probe a level** (R562, `renderer.gi.hit_read_one`, off).
// `gi_read` blends the eight cells round a point, on up to two faces, up to four levels: 8 to 64
// probes, a number that differs from ray to ray, so a wave's lanes wait for its longest walk. What
// a hit brings back is one sample of a mean over many frames, so its read need not be smooth
// itself: the face is drawn by the blend's weight and the corner by its trilinear weight (the point
// moved by a random part of a cell, then the cell it falls in), and the walk goes up only while the
// cells it meets are not whole.
//
// **It is biased, and not only noisier.** `gi_read` weighs the cells of a level by their samples,
// so a thin cell beside a whole one counts for little; here the thin one is drawn as often as its
// place says, and each time it sends most of its share up to the next level. Two cells of equal
// weight and light 1, one whole and one with a tenth of the samples, under a whole coarser cell of
// light 4: 1.25 by the full read's counts (1.05 with `renderer.gi.reveal`) and 2.35 on average by
// this one. There is no reveal here and no measured spread. The two agree on average only where the
// cells round the point are all there and whole.
//
// **A corner with no cell is drawn again** at the same level, `k_gi_read_one_draws` times in all,
// and then the point's own cell is asked: half the corners round a wall lie off it, where no sample
// ever lands, and `gi_read` divides by the weight of the cells that are there. Sent up a level
// instead, a dim room read cells metres wide that hold its lit window, and stood brighter than it
// is. The draws end, so this too is near that division and not it. `taken` and `ratio` are
// `gi_read`'s.
static const uint k_gi_read_one_draws = 3u;
float gi_read_one(ResolveParams* params, float3 position, uint level, uint levels, float3 normal,
                  bool crown, inout uint rng, out float3 ratio) {
  ratio = float3(0.0);
  uint face = k_gi_face_crown;
  float confident = float(gi_confident(params->gi_flags));
  if (crown) {
    confident = min(confident * float(k_gi_crown_weight), 65535.0);
  } else {
    float second_size;
    float largest;
    const uint second = gi_second_face(normal, second_size, largest);
    const float w =
        (params->gi_flags & k_gi_faces) != 0u ? gi_face_blend(largest, second_size) : 0.0;
    face = rng_next(rng) < w ? second : gi_face(normal);
  }
  const int64_t3 mm = gi_point_mm(params->eye, position);
  const uint last = min(level + levels, k_gi_levels);
  float remaining = 1.0;
  float3 acc = float3(0.0);
  [loop] for (uint l = level; l < last && remaining > k_gi_read_stop; ++l) {
    const int64_t size = gi_cell_mm(l);
    uint slot = k_gi_no_slot;
    [loop] for (uint draw = 0u; draw <= k_gi_read_one_draws && slot == k_gi_no_slot; ++draw) {
      float3 jitter = float3(0.5);  // the last: the point's own cell
      if (draw < k_gi_read_one_draws) {
        const float2 uv = rng_next2(rng);
        jitter = float3(uv, rng_next(rng));
      }
      const int64_t3 at = mm - int64_t3(size / 2) + int64_t3(jitter * float(size));
      const int64_t3 cell =
          int64_t3(terrain_floor_div(at.x, size), terrain_floor_div(at.y, size),
                   terrain_floor_div(at.z, size));
      slot = gi_find_folded(params, gi_hash(cell, l, face));
    }
    if (slot == k_gi_no_slot) continue;
    uint samples;
    const float3 mean = gi_mean(params->gi_cells, params->gi_count, slot, samples);
    const float share = remaining * min(float(samples) / confident, 1.0);
    acc += share * mean;
    remaining -= share;
  }
  const float taken = 1.0 - remaining;
  if (!(taken > 0.0)) return 0.0;
  ratio = acc / taken;
  return taken;
}

// **Stage 1b: the bounce** (`k_gi_bounce`). What a ray brings back: the environment where it
// escapes; where it hits, the hit point's radiance towards it — its material's albedo (the base
// colour at level 0, decoded through `hit_visible_entry` and the material table as the reference
// tracer decodes a hit) lit by the sun under one shadow ray, and by the cache's own value at the
// hit's cell, which is what carries the light of the bounces before it, so the cache converges to
// more than one bounce. A hit whose cells are empty takes the bounded fallback (stage 2, below).
// The nearest surface is found with the shadow rays' masks decided as they decide them (a masked
// candidate by its mask at level 0, the opaque proxy's solid clusters, a caster as solid), kept
// nearest rather than first. `base` is the harmonics' luminance the sample is a ratio to, read only
// with the shading out (R431).
//
// A hit's light is a function of its own, `gi_shade_hit`, over what the ray committed (`GiHit`,
// with the ray query's own names, so the shading reads one or the other). With GI_SPLIT (R564,
// gi_split.slang) the hit is kept for another program and brings nothing here.
struct GiHit {
  uint geometry;
  uint instance_id;
  uint primitive;
  float2 bary;
  float t;
  uint CommittedGeometryIndex() { return geometry; }
  uint CommittedInstanceID() { return instance_id; }
  uint CommittedPrimitiveIndex() { return primitive; }
  float2 CommittedTriangleBarycentrics() { return bary; }
  float CommittedRayT() { return t; }
};
#ifdef GI_SPLIT
static bool g_gi_deferred = false;
static GiHit g_gi_found;
#endif
float3 gi_bounce(ResolveParams* params, float3 origin, float3 dir, float base) {
  RayQuery<RAY_FLAG_NONE> query;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = dir;
  ray.TMin = 0.0;
  ray.TMax = 1e30;
  const bool masked = (params->shadow_flags & k_shadow_alpha_masks) != 0;
  const uint flags =
      masked ? ((params->shadow_flags & k_shadow_micromap_2state) != 0 ? k_ray_flag_force_omm_2_state
                                                                        : 0u)
             : RAY_FLAG_FORCE_OPAQUE;
  // G268 (gfx::k_gi_step_bounce_mask): with renderer.sward.caster_sun_only the frame's records carry
  // the bounce's bit where they carry the caster bit, but for the near blades, so this ray passes
  // them; every other frame it traces the caster bit as the shadow rays do.
  const uint ray_mask =
      (g_push.gi_step_flags & k_gi_step_bounce_mask) != 0u ? k_gi_ray_mask_bounce : k_ray_mask_caster;
  query.TraceRayInline(g_scenes[params->scene], flags, ray_mask, ray);
  MaskTables masks = no_mask_tables();
  masks.materials = params->materials;
  masks.cluster_materials = params->cluster_materials;
  masks.attributes = params->attributes;
  masks.fade = params->fade;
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
  if (gi_term_out(k_gi_out_shading)) {  // R431: the ray alone
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return float3(base * k_gi_out_escaped);
    return float3(base * (query.CommittedRayT() < k_gi_open_near_m ? k_gi_out_near : k_gi_out_hit));
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return gi_environment(params, dir);
  GiHit found;
  found.geometry = query.CommittedGeometryIndex();
  found.instance_id = query.CommittedInstanceID();
  found.primitive = query.CommittedPrimitiveIndex();
  found.bary = query.CommittedTriangleBarycentrics();
  found.t = query.CommittedRayT();
#ifdef GI_SPLIT
  g_gi_found = found;
  g_gi_deferred = true;
  return float3(0.0);
#else
  return gi_shade_hit(params, origin, dir, found);
#endif
}

// **R586: the sky, asked of from a bounce's hit** by one cosine-weighted ray about its normal: the
// environment along it where nothing stands before it, nothing where something does. It leaves the
// surface and is mirrored through the triangle's plane as `gi_trace_and_add`'s ray is, and carries
// what that ray carries where it escapes, so its mean is the hit's open-sky light with the
// geometry's own shade in it. Nothing is said of the light off whatever stands before it: that is
// the cache's to bring. The seed is the sample's pixel, the cache's frame and the bounce's own
// direction, which the split's list keeps whole, so both forms of the pass draw one ray.
//
// The rays are outside `renderer.gi.rays_per_frame`: which hits have stored light is known only at
// the hit, and a claim on the budget there would make the picture follow the waves' order. They are
// counted instead, a wave's lanes together.
float3 gi_hit_sky(ResolveParams* params, SceneGeometry geo, InstanceDesc instance, Surface hit,
                  float3 n, float3 ray_dir) {
  uint rng = rng_seed(g_fade_pixel, gi_now(params),
                      0x7f4a7c15u ^ asuint(ray_dir.x) ^ hit_lamps_hash(asuint(ray_dir.z)));
  float3 tangent;
  float3 bitangent;
  onb_from_normal(n, tangent, bitangent);
  float3 dir = to_world(sample_cosine_hemisphere(rng_next2(rng)), tangent, bitangent, n);
  const float below = dot(dir, hit.geometric);
  if (below <= 0.0) dir = normalize(dir - 2.0 * below * hit.geometric);
  const uint asked = WaveActiveCountBits(true);
  if (WaveIsFirstLane()) {
    ((Atomic<uint>*)gi_first_list(params))[k_gi_list_sky_rays].add(asked);
  }
  const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
  if (shadow_ray_blocked(params, k_gi_traced, hit.position + hit.geometric * bias, dir, 1e30)) {
    return float3(0.0);
  }
  return gi_environment(params, dir);
}

// The light a bounce's hit brings back towards the ray.
float3 gi_shade_hit(ResolveParams* params, float3 origin, float3 dir, GiHit query) {
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const uint visible_index = hit_visible_entry(params->hit_entries, params->instances,
                                               query.CommittedGeometryIndex(),
                                               query.CommittedInstanceID());
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               query.CommittedInstanceID(), is_static);
  const InstanceDesc instance = instances[entry.x];
  const TriangleFetch tri =
      fetch_triangle(geo, instance, visible_index, entry.y, query.CommittedPrimitiveIndex() & 0xff);
  const float2 bary = query.CommittedTriangleBarycentrics();
  const Surface hit =
      surface_at(geo, instance, tri, float3(1.0 - bary.x - bary.y, bary.x, bary.y), origin);
  const ResolveMaterial material = tinted_material_of(geo, instance, entry.y);  // R261
  // R431: a grey surface in place of the ground's blend, the projection and the textures. The
  // material's record is still read above: its flags choose foliage, the crown, the specular and a
  // pane's share (R270) below, the lighting's. The grey is the declaration's own value, so no path
  // can read the surface unwritten; with the term in, the ground or the textures write over it all.
  const bool grey = gi_term_out(k_gi_out_material);
  MaterialSample sampled = gi_grey_sample();
  bool ground = grey;
#ifdef MATERIAL_TERRAIN
  // **A hit on the ground takes the ground's own material** (stage 5; R129's
  // `terrain_hit_material`, terrain_material.slang: the masks' weights at the hit blending the
  // layers' mean colours and roughness, the root under a thin cover, the snow's and the beach's
  // responses and the porous ground's wetness). Until then a bounce off a terrain tile read the
  // root material's base colour, which is the record's first layer: the forest's tan banks and its
  // bare paths bounced their meadow's green. The footprint is a twentieth of the ray's length — a
  // cosine ray stands for a wide patch of what it met — and never under the hit's own cell, so
  // the masks are read at a coarse mip and the bounce's colour is the patch's, not a texel's.
  // Only the terrain module (gi_update_terrain.slang) has the branch; the plain one is the bytes
  // it was.
  if (!grey && (material.flags & k_material_terrain_layers) != 0) {
    const float cell =
        k_gi_cell_min_m *
        float(1u << gi_level(length(hit.position - params->camera.xyz), params->gi_cell_scale));
    ground = terrain_hit_material(geo, material, hit.position,
                                  max(cell, 0.05 * query.CommittedRayT()), sampled);
  }
#endif
  if (!ground) {
    const float2 surface_uv =
        hit.uv + terrain_uv_offset(instance, params->terrain_uv_x0_mm, params->terrain_uv_z0_mm,
                                   params->terrain_uv_per_mm);
    // R236: a projected material on its planes at level 0, as the bounce reads every material.
    sampled = material_projected(material)
                  ? sample_material_projected(
                        material,
                        project_surface(instance, material, tri,
                                        float3(1.0 - bary.x - bary.y, bary.x, bary.y), hit.normal),
                        false)
                  : sample_material(material, material_uv(material, surface_uv * material.uv_scale));
    // R244: as the resolve multiplies it, so a coloured wall bounces its colour.
    if (k_scene_vertex_color)
      sampled.albedo *= vertex_color_tint(geo, instance, tri,
                                          float3(1.0 - bary.x - bary.y, bary.x, bary.y));
  }
  float3 n = hit.normal;
  if (dot(n, hit.geometric) < 0.0) n = -n;
  BrdfSurface surface;
  surface.albedo = sampled.albedo;
  surface.normal = n;
  surface.view = -dir;
  surface.roughness = sampled.roughness;
  surface.metallic = sampled.metallic;
  surface.specular = material_specular(material);  // R234, as the resolve reads it
  surface.diffuse_keep = material_diffuse_keep(material);  // R235: whole at a hit, but for R270's
  float3 light = sampled.emissive;
  // R469: the clear coat over the hit's surface, as a traced hit's (hit_shade.slang).
  const BrdfCoat coat = material_coat(material, n, hit.geometric, surface.view, 0.0);
  if (k_scene_coat && coat.weight > 0.0) light *= 1.0 - coat.share;
  const float3 sun_dir = params->sun.xyz;
  // **A foliage hit is lit as the resolve lights it** (R177; renderer.md, "Foliage lit from both
  // sides"; brdf.slang, "foliage"): the sun from behind its sheet through `transmit` and, for its
  // sphere's share, from any side, the shadow ray from the light's side of its plane — so the light
  // a bounce brings back from under a canopy is the leaves' lit-through green, not a sheet's dark
  // back. `optics` is the material's byte (the crown's `foliage` below is the cache's own rule).
  const bool optics = material_is_foliage(material);
  const float transmit = optics ? material_foliage_transmit(material) : 0.0;
  const float spread = optics ? material_foliage_spread(material) : 0.0;
  if (optics ? brdf_foliage_lights(surface, sun_dir, transmit, spread) : dot(n, sun_dir) > 0.0) {
    const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
    const float3 side = optics ? ray_side(hit.geometric, sun_dir) : hit.geometric;
    if (gi_term_out(k_gi_out_sun) ||  // R431: the hit lit as if nothing stood before the sun
        !shadow_ray_blocked(params, k_shadow_sun, hit.position + side * bias, sun_dir, 1e30)) {
      float3 sun = float3(params->sun.w);
      if (params->sky_params != 0) {
        SkyParams* sky = (SkyParams*)params->sky_params;
        sun = sky_light_at(sky, hit.position, sun_dir, sky->sun_illuminance.rgb);
      }
      float3 lit = optics ? brdf_foliage_direct(surface, sun_dir, sun, transmit, spread)
                          : brdf_direct(surface, sun_dir, sun);
      if (k_scene_coat && coat.weight > 0.0) lit = brdf_coat_over(coat, surface, sun_dir, sun, lit);
      light += lit;
    }
  }
  // **R347: the fires and lamps at the hit** (hit_shade.slang, `hit_lamps`; renderer.md, "What a
  // traced hit is lit by"), compiled in by the one bit of the resolve's word this pipeline is made
  // with; its seed the sample's pixel and the ray's direction, so two rays of a pixel choose apart.
  if (hit_lamps_compiled()) {
    const float bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
    const uint seed = hit_lamps_hash(g_fade_pixel.x * 0x8da6b343u ^ g_fade_pixel.y * 0xd8163841u ^
                                     asuint(dir.x) ^ hit_lamps_hash(asuint(dir.z)));
    light += hit_lamps(params, surface, coat, hit.position, hit.geometric, optics, transmit, spread,
                       bias, true, seed);
  }
  // The cache at the hit, and **nothing** where its cells are empty: only the picture's pixels
  // sample, so a surface out of every view (the wall behind the eye, a trunk's far side) has no
  // cells, and taking the open sky's harmonics there lit the inside of the box as if it had no
  // walls (the box went from FLIP 0.20 under `sky` to 0.44). Nothing there is the reference's
  // two-bounce answer for that hit — its own light and no more — so it errs dark, by the bounces
  // past the second off surfaces nobody sees.
  //
  // **Stage 2: the coarser levels, then a bounded fallback.** The hit reads its own level and up
  // to three coarser (`k_gi_ladder`; the sample pass adds every sample to the same four), so a wall
  // behind the eye takes the light of a coarse cell some pixel in view reached; where none has
  // samples it takes the harmonics times the ray's openness (`gi_openness`: nothing for a hit
  // within a metre, which is enclosed, all of it past ten, which is open), never the raw harmonics,
  // which lit the inside of the box as open sky.
  //
  // **Stage 5: the hit walks the ladder too**, and leans on that fallback in proportion where the
  // levels together hold a handful of samples (`gi_confidence_weight`), so a hit's light does not
  // step when its first cell appears — which is what the cells the hit feeds would then average.
  //
  // **Stage 7: a hit on foliage reads the crown's cells and its own prior**, as a foliage pixel
  // does (`scene_ambient`): the harmonics there are the harmonics under the tree's own shade.
  float3 ratio = float3(0.0);
  float3 harmonics = gi_harmonics(params, n);
  const bool fallback = (params->gi_flags & k_gi_hit_fallback) != 0u;
  const float crown = gi_surface_crown(params, material, instance, hit.position, n);
  const bool foliage = crown > 0.0;
  if (foliage) harmonics *= crown;
  float3 ambient = fallback ? harmonics * gi_openness(query.CommittedRayT()) : float3(0.0);
  const uint hit_level =
      gi_level(length(hit.position - params->camera.xyz), params->gi_cell_scale);
  float taken = 0.0;
  if (!gi_term_out(k_gi_out_read)) {  // R431: without it, the fallback's light alone
    // R588: the ladder's own top stays the top. A crown's read is coarser already.
    uint up = 0u;
    if (k_gi_hit_coarse_start && !foliage) {
      up = gi_hit_levels_up(query.CommittedRayT(), hit_level, fallback ? k_gi_ladder : 2u);
    }
    const uint read_level =
        min(hit_level + (foliage ? k_gi_crown_read : up), k_gi_levels - 1u);
    const uint read_levels = foliage ? k_gi_crown_read_levels : (fallback ? k_gi_ladder : 2u) - up;
    if (gi_term_out(k_gi_hit_read_one)) {  // R562
      uint rng = rng_seed(g_fade_pixel, gi_now(params), 0x5bd1e995u);
      taken = gi_read_one(params, hit.position, read_level, read_levels, hit.normal, foliage, rng,
                          ratio);
    } else {
      taken = gi_read(params->gi_cells, params->gi_count, params->gi_flags, params->eye,
                      hit.position, read_level, read_levels, hit.normal, ratio, foliage);
    }
  }
  // R586: what the cells do not answer for is asked of the sky, in place of the guess by the ray's
  // length. Not on foliage, whose fallback holds its crown's own shade, and not where the scene
  // names no sky: that picture is the one without the setting.
  if (k_gi_hit_sky_ray && fallback && !foliage && params->sky_params != 0 &&
      gi_confidence_weight(taken) < 1.0) {
    ambient = gi_hit_sky(params, geo, instance, hit, n, dir);
  }
  if (taken > 0.0) {
    ambient = lerp(ambient, ratio * gi_luminance(harmonics), gi_confidence_weight(taken));
  }
  // The albedo the hemisphere's diffuse takes (R234; brdf.slang, `brdf_env_albedo`): the albedo,
  // less what a declared reflectance takes beyond the stand-in's.
  const float3 env_albedo = brdf_env_albedo(surface, max(dot(n, surface.view), 0.0));
  if (optics) {
    // Foliage's ambient as the resolve and the reflection take it (R177; brdf.slang,
    // `brdf_foliage_ambient`): the hemisphere the sheet's back sees through the transmittance and
    // the sphere's share over the view's two directions, each scaled by what the cache let
    // through of the front's raw hemisphere.
    const float3 raw = gi_harmonics(params, n);
    const float3 gain = select(raw > float3(1e-9), ambient / max(raw, float3(1e-9)), float3(1.0));
    const float3 diffuse = brdf_foliage_ambient(
        ambient, gain * gi_harmonics(params, -n), gain * gi_harmonics(params, surface.view),
        gain * gi_harmonics(params, -surface.view),
        brdf_foliage_share(sampled.albedo, transmit), spread);
    return light + diffuse * env_albedo * (1.0 - sampled.metallic);
  }
  // R469: under a coat the diffuse keeps what the coat leaves it. The coat's own share of the
  // ambient is left out with the surface's specular share, which this bounce never added.
  if (k_scene_coat && coat.weight > 0.0) ambient *= 1.0 - coat.share;
  return light + ambient * env_albedo * (1.0 - sampled.metallic);
}

// A cell's stamp: the cache's frame, and — a foliage cell's — the bit the fold knows it by
// (`k_gi_stamp_crown`, stage 8: its history is `k_gi_crown_history_frames`).
// Fifteen bits of the frame, in the low half of the cell's second word (gfx::gi_stamp_age).
uint gi_stamp(ResolveParams* params, bool crown) {
  return (gi_now(params) & k_gi_stamp_frames) | (crown ? k_gi_stamp_crown : 0u);
}
// The stamp into a cell's second word, keeping its high half (the short mean, which only the fold
// writes): every writer of a frame stores the same word, so the race between them writes one value.
void gi_stamp_cell(uint* word, uint stamp) { *word = (*word & 0xffff0000u) | stamp; }

void gi_add(ResolveParams* params, uint slot, uint3 fixed, uint weight, bool crown) {
  Atomic<uint>* words =
      (Atomic<uint>*)gi_cell_words(params->gi_cells, params->gi_count) + slot * k_gi_cell_words;
  words[1].store((words[1].load() & 0xffff0000u) | gi_stamp(params, crown));
  words[2].add(weight);
  words[3].add(fixed.x);
  words[4].add(fixed.y);
  words[5].add(fixed.z);
}

// A pixel's surface as the resolve reconstructs it; false for a pixel with none (the sky, a tile
// no view covers).
bool gi_pixel_surface(ResolveParams* params, uint2 p, out Surface s, out InstanceDesc instance,
                      out float crown) {
  s = (Surface)0;
  instance = (InstanceDesc)0;
  crown = -1.0;
  if (params->coverage != 0) {
    uint* tiles = (uint*)params->coverage;
    if (tiles[(p.y >> 5) * params->coverage_pitch + (p.x >> 5)] == 0) return false;
  }
  uint64_t* visibility = (uint64_t*)params->visibility;
  const uint64_t value = visibility[p.y * params->width + p.x];
  if (value == 0) return false;
  const uint id = uint(value & 0xffffffffu);
  const uint pair = id >> 8;
  uint2 entry;
  if (params->pairs != 0) {
    entry = ((uint2*)params->pairs)[pair];
  } else {
    entry = visible_entry(params->visible, entry_of_pair(params->pair_entries, pair));
  }
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  instance = instances[entry.x];
  const uint visible_index =
      instance.deform == k_invalid_deform ? 0u : entry_of_pair(params->pair_entries, pair);
  float3 from_eye;
  s = reconstruct_screen(geo, instance, visible_index, entry.y, id & 0xff, float2(p) + 0.5,
                         params->view_proj, params->camera.xyz, params->width, params->height,
                         from_eye);
  if (params->gi_crowns != 0) {
    crown = gi_surface_crown(params, material_of(geo, instance, entry.y), instance, s.position,
                             s.normal);
  }
  return true;
}

// The cell of a surface at `level` on its normal's face, or — foliage (`crown`, stage 7) — on
// the crown's one face.
uint64_t gi_cell_hash(ResolveParams* params, Surface s, uint l, bool crown = false) {
  const int64_t3 mm = gi_point_mm(params->eye, s.position);
  const int64_t size = gi_cell_mm(l);
  const int64_t3 c = int64_t3(terrain_floor_div(mm.x, size), terrain_floor_div(mm.y, size),
                              terrain_floor_div(mm.z, size));
  return gi_hash(c, l, crown ? k_gi_face_crown : gi_face(s.normal));
}

// The level whose cell says whether a surface is young: its own, or — foliage — the one its read
// starts at.
uint gi_young_level(uint level, bool crown) {
  return crown ? min(level + k_gi_crown_read, k_gi_levels - 1u) : level;
}

// One ray from a pixel's surface, its ratio added to the cells of the ladder (`k_gi_ladder`
// levels from the pixel's own; from `first` levels above it for a sample round the eye, whose own
// level takes too few to be worth its cells). Returns the samples the pixel's own cell averaged
// before this frame (the young test's count): 0 where the bucket was full or `first` skipped it,
// 0xffffffff where the sky gives no scale.
//
// **Foliage** (`crown` positive, stage 7): the sample adds its ratio undivided and its own prior
// to the count, in sixteenths (`gi_crown_weight`), so a cell's mean is its samples' light over
// their priors — the light outside the crown's own shade; the cells are the crown's (one face),
// `k_gi_crown_first` to the ladder's last level above the surface's own, and the count returned
// is, in whole samples, the cell's its read starts at.
// The samples this thread drew with a trained guide behind them (the frame's count,
// `k_gi_stat_guided`, is summed a wave at a time by the caller).
static uint g_gi_guided = 0u;
uint gi_trace_and_add(ResolveParams* params, uint2 p, Surface s, InstanceDesc instance,
                      uint first, float crown) {
  const bool foliage = crown > 0.0;
  const float base = gi_luminance(gi_harmonics(params, s.normal));
  if (!(base > 0.0)) return 0xffffffffu;
  const uint level = gi_level(length(s.position - params->camera.xyz), params->gi_cell_scale);
  // **R171's fifth leg: the guide** (gi_guide.slang; renderer.md, "R171: where a dark room's light
  // comes from"). The guide of the surface's coarse cell — the ladder's top, made by the picture's
  // own samples (`first` 0) and only found by a sample round the eye — once it averages
  // `k_gi_guide_trained` samples and holds any light at all.
  uint64_t guide = 0;
  uint guide_sum = 0u;
  float alpha = 0.0;
  if (!foliage && (params->gi_shell_pad & k_gi_guide) != 0u) {
    const uint slot = gi_guide_slot(
        params->gi_cells, params->gi_count,
        gi_guide_hash(gi_cell_hash(params, s, min(level + k_gi_guide_up, k_gi_levels - 1u))),
        first == 0u);
    if (slot != k_gi_no_guide) {
      guide = gi_guide_at(params->gi_cells, params->gi_count, slot);
      uint* words = (uint*)guide;
      guide_sum = words[4];
      // Its share of the mixture grows with the folds behind it (the sixth leg; gi_guide_alpha).
      if (guide_sum != 0u) alpha = gi_guide_alpha(words[3], words[6]);
      // A sample round the eye adds only to a guide a fold has already trained: whether it finds
      // one a pixel's sample is making in this same pass is the order threads reach the claim,
      // and the guide's sums, and so the picture, would depend on it (the translation case
      // differed on some four thousand pixels before this line; not run again since).
      if (first != 0u && words[3] < k_gi_guide_trained) guide = 0;
    }
  }
  // One cosine-weighted direction about the interpolated normal; one that the triangle's own plane
  // hides is mirrored through that plane, so the ray never starts into its own surface.
  uint rng = rng_seed(p, gi_now(params), 0x9e3779b9u);
  float3 tangent;
  float3 bitangent;
  onb_from_normal(s.normal, tangent, bitangent);
  float3 dir = to_world(sample_cosine_hemisphere(rng_next2(rng)), tangent, bitangent, s.normal);
  float below = dot(dir, s.geometric);
  // With a trained guide the direction is the guide's instead, `alpha` of the time: a bin by its
  // share, a point uniform in the bin's solid angle. One the surface's own plane hides brings
  // nothing and is not traced: the lobe has no density there.
  uint bin = k_gi_guide_bins;
  bool lit = true;
  if (alpha > 0.0) {
    ++g_gi_guided;
    const float choose = rng_next(rng);
    if (choose < alpha) {
      const float u = rng_next(rng);
      const float2 uv = rng_next2(rng);
      bin = gi_guide_draw(guide, guide_sum, u);
      dir = gi_guide_direction(bin, uv);
      below = dot(dir, s.geometric);
      lit = below > 0.0;
    }
  }
  if (lit && below <= 0.0) dir = normalize(dir - 2.0 * below * s.geometric);
  // What the sample counts for: the lobe's density at its direction over the mixture's (the
  // one-sample form of multiple importance sampling; gfx::gi_guide_weight). The lobe's density is
  // the cosine's about the normal plus that of the direction the mirror above folds onto this one,
  // so the weighted sample's expectation is the unguided sample's, mirror and all.
  float counts = 1.0;
  if (guide != 0 && lit && bin == k_gi_guide_bins) bin = gi_guide_bin(dir);
  if (alpha > 0.0) {
    counts = 0.0;
    if (lit) {
      const float3 mirrored = dir - 2.0 * dot(dir, s.geometric) * s.geometric;
      const float lobe = (max(dot(dir, s.normal), 0.0) + max(dot(mirrored, s.normal), 0.0)) *
                         (1.0 / 3.14159265359);
      counts = gi_guide_weight(lobe, gi_guide_pdf(gi_guide_share(guide, bin), guide_sum), alpha);
      lit = counts > 0.0;
    }
  }
  const SceneGeometry geo = geometry_of(params);
  const float ray_bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
  g_fade_pixel = p;
  const float3 origin = s.position + s.geometric * ray_bias;
  float3 radiance = float3(0.0);
  if (!lit) {
    // Nothing to trace.
  } else if ((params->gi_flags & k_gi_bounce) != 0u) {
    radiance = gi_bounce(params, origin, dir, base);
  } else if (!shadow_ray_blocked(params, k_gi_traced, origin, dir, 1e30)) {
    radiance = gi_environment(params, dir);
  }
  const float3 ratio = min(radiance / base, float3(k_gi_ratio_max)) * counts;
  // The guide learns from every sample of its cell, guided or not: the light the sample brought,
  // as it counts, to the bin of its direction.
  if (guide != 0) {
    gi_guide_add(guide, lit ? bin : 0u, gi_luminance(ratio), gi_now(params) & k_gi_stamp_frames);
  }
  const uint weight = foliage ? gi_crown_weight(crown) : 1u;
  const uint3 fixed = uint3(ratio * k_gi_fixed + 0.5) * (foliage ? k_gi_crown_weight : 1u);
  // The ladder (stage 5): the pixel's level and the three coarser, consecutive, so a surface
  // whose level just changed as the eye came nearer reads the cells that were its own and its
  // parents' a frame ago, and the coarsest of them takes enough samples in one frame to be read
  // on it.
  uint own = 0u;
  // Foliage skips its own level (leaf-sized cells that never fill and nothing reads); a far crown
  // whose levels end at the last keeps that one.
  const uint from = foliage ? min(level + max(first, k_gi_crown_first), k_gi_levels - 1u)
                            : level + first;
  const uint young = gi_young_level(level, foliage);
  // R171's third leg (gfx::gi_memory_fold): a change a coarser cell of this ladder saw in its last
  // fold is handed to every finer cell of it, which then goes back to today's history.
  const bool memory = !foliage && (params->gi_flags & k_gi_memory) != 0u;
  uint slots[k_gi_ladder];
  uint taken = 0u;
  for (uint l = from; l < min(level + k_gi_ladder, k_gi_levels); ++l) {
    const uint slot = gi_insert(params->gi_cells, params->gi_count, gi_now(params),
                                gi_cell_hash(params, s, l, foliage));
    if (l == young && slot != k_gi_no_slot) {
      own = gi_samples(params->gi_cells, params->gi_count, slot) /
            (foliage ? k_gi_crown_weight : 1u);
    }
    if (slot != k_gi_no_slot) gi_add(params, slot, fixed, weight, foliage);
    slots[taken] = slot;
    ++taken;
  }
  // The fourth leg: a light a coarser cell sees moving (k_gi_cell_following) is handed down the same
  // way, and the finer cells fold that frame at today's rate.
  if (memory) {
    Atomic<uint>* words = (Atomic<uint>*)gi_cell_words(params->gi_cells, params->gi_count);
    uint flags = 0u;
    for (uint i = taken; i > 0u; --i) {
      const uint slot = slots[i - 1u];
      if (slot == k_gi_no_slot) continue;
      if (flags != 0u) words[slot * k_gi_cell_words + 2u].or(flags);
      const uint seen = words[slot * k_gi_cell_words + 1u].load();
      if ((seen & k_gi_cell_changed) != 0u) flags |= k_gi_frame_drop;
      if ((seen & k_gi_cell_following) != 0u) flags |= k_gi_frame_follow;
    }
  }
#ifdef GI_SPLIT
  if (g_gi_deferred) {
    gi_defer_hit(params, p, origin, dir, base, counts, guide, bin, slots, taken, foliage);
  }
#endif
  return own;
}

// **Stage 8: a direction round the eye whose cells are whole is not sampled again every frame**
// (renderer.md, "Indirect light", "Stage 8"). A sample round the eye is three rays — the eye's,
// the bounce's and the sun's at the hit — into cells no pixel reads until the eye turns; once the
// finest cell it would add to averages the samples a read takes a cell whole at, more samples buy
// that cell nothing a turn would show. So such a direction stops at the eye's ray: its cells are
// stamped, which keeps them from the fold's age, and it takes its bounce one frame in
// `renderer.gi.shell_refresh` (eight; `gfx::gi_shell_word`'s third byte: 1 is every frame, stage
// 7's pass, and 0 never), which is what lets the cells follow the sun. True where the direction
// is kept so; `first` as `gi_trace_and_add` takes it.
//
// The word is `ResolveParams::gi_shell_word` on the CPU and this mirror's `gi_shell_pad`: the
// mirror keeps the name it had while the word was padding, so that the resolve's modules, which
// declare the block and never read the word, are the bytes they were.
uint gi_shell_word(ResolveParams* params) { return params->gi_shell_pad; }

bool gi_shell_keep(ResolveParams* params, uint i, Surface s, uint first, float crown) {
  const uint refresh = (gi_shell_word(params) >> 16) & 0xffu;
  if (refresh == 1u) return false;
  const bool foliage = crown > 0.0;
  const uint level = gi_level(length(s.position - params->camera.xyz), params->gi_cell_scale);
  const uint from = foliage ? min(level + max(first, k_gi_crown_first), k_gi_levels - 1u)
                            : level + first;
  const uint last = min(level + k_gi_ladder, k_gi_levels);
  if (from >= last) return false;
  const uint slot =
      gi_find(params->gi_cells, params->gi_count, gi_cell_hash(params, s, from, foliage));
  const uint whole =
      min(gi_confident(params->gi_flags) * (foliage ? k_gi_crown_weight : 1u), 0xffffu);
  if (gi_samples(params->gi_cells, params->gi_count, slot) < whole) return false;
  if (refresh != 0u && (gi_now(params) + gi_shell_hash(i)) % refresh == 0u) return false;
  uint* words = (uint*)gi_cell_words(params->gi_cells, params->gi_count);
  gi_stamp_cell(&words[slot * k_gi_cell_words + 1u], gi_stamp(params, foliage));
  for (uint l = from + 1u; l < last; ++l) {
    const uint up =
        gi_find(params->gi_cells, params->gi_count, gi_cell_hash(params, s, l, foliage));
    if (up != k_gi_no_slot)
      gi_stamp_cell(&words[up * k_gi_cell_words + 1u], gi_stamp(params, foliage));
  }
  return true;
}

// **Who asks for a young ray**: a window's second pixel whose own cell averages under `k_gi_young`
// samples, or is not there. One function for both forms of the pass (this file's and
// gi_split.slang's), so they cannot come to ask differently.
bool gi_young_asks(ResolveParams* params, Surface s, float crown) {
  const uint level = gi_young_level(
      gi_level(length(s.position - params->camera.xyz), params->gi_cell_scale), crown > 0.0);
  const uint slot =
      gi_find(params->gi_cells, params->gi_count, gi_cell_hash(params, s, level, crown > 0.0));
  return gi_samples(params->gi_cells, params->gi_count, slot) <
         k_gi_young * (crown > 0.0 ? k_gi_crown_weight : 1u);
}

// **And who is given one**: those that ask while the step's claims are under the young half. **Every
// lane calls it**, from no branch of its own: the claim is one atomic a wave.
bool gi_young_given(ResolveParams* params, bool want) {
  Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
  const uint wanted = WaveActiveCountBits(want);
  uint first = 0u;
  if (WaveIsFirstLane() && wanted != 0u) first = header[k_gi_ray_count].add(wanted);
  first = WaveReadLaneFirst(first);
  // Stage 4: the shell's samples (two rays a direction at most) come out of the young half; the
  // renderer keeps them inside it (`gfx::gi_shell_ray_cost`).
  const uint half_left = params->gi_rays - params->gi_rays / 2u;
  const uint young_budget =
      half_left > params->gi_shell_cost ? half_left - params->gi_shell_cost : 0u;
  return want && first + WavePrefixCountBits(want) < young_budget;
}

// **The rays go where the cells are young** (stage 2). Thread `t` owns a window of `gi_stride`
// pixels (the trickle stride: half the frame's budget). Its first candidate, at an offset that
// turns with the frame, is the trickle every cell keeps and always takes a ray; its second, half
// a window on, takes one only where its own cell is young (under `k_gi_young` samples, or none)
// and only while the frame's young claims are under the half of the budget (`gi_rays`) the
// trickle leaves, so a newly seen region fills in a few frames, a converged one costs half the
// rays stage 1 spent, and the two together never pass the budget. Which young pixels get rays
// when their half runs out is the order waves reach the count; below it, the picture does not
// depend on order.
void gi_sample_pixel(ResolveParams* params, uint t) {
  const uint pixels = params->width * params->height;
  const uint stride = params->gi_stride;
  const uint offset = (gi_now(params) + pcg_hash(t)) % stride;
  const uint index = t * stride + offset;
  Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
  // Every lane reaches every wave operation below: the counts are one atomic a wave, not one a
  // thread, which on the frame's million samples would queue on four words.
  Surface s;
  InstanceDesc instance;
  float crown = -1.0;
  bool trickle = false;
  if (index < pixels) {
    trickle = gi_pixel_surface(params, uint2(index % params->width, index / params->width), s,
                               instance, crown);
  }
  uint own = 0xffffffffu;
  if (trickle) {
    own = gi_trace_and_add(params, uint2(index % params->width, index / params->width), s, instance,
                           0u, crown);
  }
  const bool young_own = trickle && own < k_gi_young;
  // The second candidate: half a window on, a ray only where its own cell is young, and only for
  // the half of the budget the trickle does not take (its stride is half the budget's, so the
  // two never pass `gi_rays` together).
  bool want = false;
  uint2 q = uint2(0u);
  // R232: no surface, the values `gi_pixel_surface` itself gives a pixel with none. No thread
  // samples from them: `traced` holds only where `want` does, and `want` is set only where that
  // call wrote both and answered true. slangc sees only that they were assigned on some paths,
  // and warned (E41035).
  Surface sq = (Surface)0;
  InstanceDesc iq = (InstanceDesc)0;
  float crown_q = -1.0;
  if (stride >= 2u && (params->gi_flags & k_gi_young_rays) != 0u) {
    const uint young_index = t * stride + (offset + stride / 2u) % stride;
    if (young_index < pixels) {
      q = uint2(young_index % params->width, young_index / params->width);
      if (gi_pixel_surface(params, q, sq, iq, crown_q)) want = gi_young_asks(params, sq, crown_q);
    }
  }
  const bool traced = gi_young_given(params, want);
  if (traced) gi_trace_and_add(params, q, sq, iq, 0u, crown_q);
  const uint rays = WaveActiveCountBits(trickle) + WaveActiveCountBits(traced);
  const uint samples = WaveActiveCountBits(trickle);
  const uint young = WaveActiveCountBits(young_own);
  const uint guided = WaveActiveSum(g_gi_guided);
  if (WaveIsFirstLane()) {
    if (rays != 0u) header[k_gi_stat_rays].add(rays);
    if (samples != 0u) header[k_gi_stat_samples].add(samples);
    if (young != 0u) header[k_gi_stat_young].add(young);
    if (guided != 0u) header[k_gi_stat_guided].add(guided);
  }
}

// gfx::gi_window_tiled (R561), the same statements but for the types' names, which the case `gi
// windows: the shader's order and its flag are the header's` holds: the window thread `t` takes
// under `renderer.gi.tile_windows`, 4 windows by 8 rows to a wave of 32, each window once. The
// threads past the last window (the dispatch is whole workgroups) stay past it.
uint gi_window_tiled(uint t, uint width, uint height, uint stride) {
  const uint windows = (width * height + stride - 1u) / stride;
  const uint nearest = (width + stride / 2u) / stride;
  const uint pitch = nearest < 1u ? 1u : nearest;
  const uint across = pitch / 4u;
  if (across == 0u) return t;
  const uint down = windows / pitch / 8u;
  if (t < across * down * 32u) {
    const uint block = t / 32u;
    const uint lane = t % 32u;
    return ((block / across) * 8u + lane / 4u) * pitch + (block % across) * 4u + lane % 4u;
  }
  const uint left = t - across * down * 32u;
  const uint spare = pitch - across * 4u;
  if (left < spare * down * 8u) return (left / spare) * pitch + across * 4u + left % spare;
  return down * 8u * pitch + (left - spare * down * 8u);
}
// The window a windows' thread takes: the one place the order's bit is read, for both forms.
uint gi_window_of(ResolveParams* params, uint t) {
  if ((g_push.gi_step_flags & k_gi_step_tiles) != 0u) {
    t = gi_window_tiled(t, params->width, params->height, params->gi_stride);
  }
  return t;
}

// **Stage 4: a sample round the eye** (`ResolveParams::gi_shell_rays`; renderer.md, "Indirect
// light", "Stage 4"). Direction `i` of the frame's stratified sphere (`gi_shell_direction`, turned
// by the cache's frame count) is traced from the view's eye, unless the view's frustum covers it —
// its pixels sample that part — to the nearest surface, with the shadow rays' masks
// (`trace_scene_hit`); the surface is decoded as a pixel's is (`surface_at` towards the eye, so
// its normals and so its cells' faces are the ones the view reads once it turns that way) and
// then sampled **exactly as a stride pixel is** (`gi_trace_and_add`): its cells at the level its
// distance from the eye gives and the coarser ones inserted, one cosine-weighted ray, the bounce.
// Nothing in a cell's key depends on where the eye looks, so the cells these samples fill are the
// cells the view reads after a turn. The frame's caster volume round the eye (the renderer's
// eye_shell.h) puts the geometry there into the structures these rays meet.
// Returns the rays it traced: 0 (inside the frustum), 1 (met nothing, or met a surface whose cells
// are whole: `kept`, stage 8), 2.
uint gi_shell_sample(ResolveParams* params, uint i, out bool hit, out bool near, out bool kept) {
  hit = false;
  near = false;
  kept = false;
  const float3 dir = gi_shell_direction(i, params->gi_shell_rays, params->gi_shell_columns,
                                        gi_now(params));
  const float3 eye = params->camera.xyz;
  const float4 clip = mul(params->view_proj, float4(eye + dir, 1.0));
  if (clip.w > 0.0 && abs(clip.x) <= clip.w && abs(clip.y) <= clip.w) return 0u;
  // A seed and a fade hash no pixel has (a pixel's y is under 65,535).
  const uint2 p = uint2(i, 0xffffu);
  g_fade_pixel = p;
  RayDesc ray;
  ray.Origin = eye;
  ray.Direction = dir;
  ray.TMin = 0.0;
  // Stage 8: the eye's ray stops at the reach of the volume that put the geometry round the eye
  // into the structures (`gfx::gi_shell_word`'s low half, whole metres; 0: no stop). Past it the
  // structures hold only what the frustum and the lights asked for, a part of what is there, and
  // a ray that crosses the volume without a hit otherwise walks on through every caster the sun's
  // sweep keeps to the scene's end.
  const uint reach = gi_shell_word(params) & 0xffffu;
  ray.TMax = reach != 0u ? float(reach) : 1e30;
  SceneHit h;
  if (!trace_scene_hit(params, ray, h)) return 1u;
  hit = true;
  near = h.t <= k_gi_shell_near_m;
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const uint visible_index =
      hit_visible_entry(params->hit_entries, params->instances, h.geometry, h.instance_id);
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               h.instance_id, is_static);
  const InstanceDesc instance = instances[entry.x];
  const TriangleFetch tri = fetch_triangle(geo, instance, visible_index, entry.y, h.primitive & 0xff);
  const Surface s =
      surface_at(geo, instance, tri, float3(1.0 - h.bary.x - h.bary.y, h.bary.x, h.bary.y), eye);
  float crown = -1.0;
  if (params->gi_crowns != 0) {
    crown = gi_surface_crown(params, material_of(geo, instance, entry.y), instance, s.position,
                             s.normal);
  }
  if (gi_shell_keep(params, i, s, 1u, crown)) {
    kept = true;
    return 1u;
  }
  gi_trace_and_add(params, p, s, instance, 1u, crown);
  return 2u;
}

// One thread per trickle window of the view: `ceil(width * height / gi_stride)` of them; then,
// in whole workgroups of their own (`gfx::gi_shell_base`), one per shell direction (stage 4) —
// before the windows since stage 8, behind them without `gfx::k_gi_shell_first`.
[shader("compute")]
[numthreads(64, 1, 1)]
void gi_sample_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  // The cache's first frame: the fold clears what the buffer held, so nothing is added before it.
  if (params->gi_cells == 0 || params->gi_stride == 0) return;
  if ((params->shadow_flags & k_gi_traced) == 0 || params->scene == k_no_scene) return;
  uint t = id.y * k_gi_dispatch_pitch * 64u + id.x;
  if (params->gi_shell_rays != 0u) {
    // Stage 8: the directions are the pass's first threads (`gfx::k_gi_shell_first`), so their
    // long rays run beside the windows' and the pass does not wait for them at its end; without
    // the bit they come behind the windows, as stage 4 had them. Whole workgroups either way.
    const uint windows = (params->width * params->height + params->gi_stride - 1u) / params->gi_stride;
    const bool shell_first = (gi_shell_word(params) & k_gi_shell_first) != 0u;
    const uint shell_base = shell_first ? 0u : (windows + 63u) / 64u * 64u;
    const uint shell_end =
        shell_first ? (params->gi_shell_rays + 63u) / 64u * 64u : 0xffffffffu;
    if (t >= shell_base && t < shell_end) {
      // A wave is all shell threads here (the base is whole workgroups), so the counts are one
      // atomic a wave.
      bool hit = false;
      bool near = false;
      bool kept = false;
      uint rays = 0u;
      // R431: with the term out these threads run empty and the dispatch, the windows' threads and
      // the young half's budget are what they were; the program loses one call of the bounce.
      if (gi_shell_in() && t - shell_base < params->gi_shell_rays) {
        rays = gi_shell_sample(params, t - shell_base, hit, near, kept);
      }
      const uint traced = WaveActiveSum(rays);
      const uint shell = WaveActiveCountBits(rays != 0u);
      const uint hits = WaveActiveCountBits(hit);
      const uint nears = WaveActiveCountBits(near);
      const uint keeps = WaveActiveCountBits(kept);
      if (WaveIsFirstLane()) {
        Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
        if (traced != 0u) header[k_gi_stat_rays].add(traced);
        if (shell != 0u) header[k_gi_stat_shell].add(shell);
        if (hits != 0u) header[k_gi_stat_shell_hits].add(hits);
        if (nears != 0u) header[k_gi_stat_shell_near].add(nears);
        if (keeps != 0u) header[k_gi_stat_shell_kept].add(keeps);
      }
      return;
    }
    if (shell_first) t -= shell_end;
  }
  gi_sample_pixel(params, gi_window_of(params, t));
}

// One thread per cell: the frame's samples into the mean; a cell nothing reached for
// `k_gi_max_age` frames freed, and one nothing reached for `k_gi_evict_age` freed where its bucket
// turned an insert away this frame (stage 2: a walk fills the cache with what it passed, and a
// full bucket otherwise holds its stale cells for the whole age while the cells in view cannot
// get in); with `k_gi_step_reset` every cell and the header cleared. It counts what it keeps, wave by
// wave, into the header.
[shader("compute")]
[numthreads(64, 1, 1)]
void gi_fold_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  const uint cell = id.y * k_gi_dispatch_pitch * 64u + id.x;
  if (params->gi_cells == 0 || cell >= params->gi_count) return;
  uint* keys = (uint*)gi_keys(params->gi_cells);
  uint* words = (uint*)gi_cell_words(params->gi_cells, params->gi_count) + cell * k_gi_cell_words;
  // R171's fifth leg: the guides, a thread each of the fold's first (gi_guide.slang).
  const bool guides =
      (params->gi_shell_pad & k_gi_guide) != 0u && cell < gi_guide_count(params->gi_count);
  if ((g_push.gi_step_flags & k_gi_step_reset) != 0u) {
    keys[cell] = 0u;
    for (uint i = 0u; i < k_gi_cell_words; ++i) words[i] = 0u;
    if (cell < 16u) ((uint*)params->gi_cells)[cell] = 0u;
    if (guides) {
      uint* guide = (uint*)gi_guide_at(params->gi_cells, params->gi_count, cell);
      for (uint i = 0u; i < k_gi_guide_bytes / 4u; ++i) guide[i] = 0u;
    }
    return;
  }
  if (guides) {
    gi_guide_fold(gi_guide_at(params->gi_cells, params->gi_count, cell), gi_now(params));
  }
  bool kept = false;
  bool young = false;
  bool evicted = false;
  bool expired = false;
  bool let_go = false;
  bool followed = false;
  if (keys[cell] != 0u) {
    // The frame's samples; the top bit is a change a coarser cell saw (R171's third leg).
    const uint n = words[2] & ~k_gi_frame_flags;
    const bool drop = (words[2] & k_gi_frame_drop) != 0u;
    const bool follow = (words[2] & k_gi_frame_follow) != 0u;
    // Stage 8: a foliage cell is known by its stamp's top bit, and remembers longer (below).
    const bool crown_cell = (words[1] & k_gi_stamp_crown) != 0u;
    if (n == 0u) {
      if (drop || follow) words[2] = 0u;
      const uint age = (gi_now(params) - words[1]) & k_gi_stamp_frames;
      uint* bucket = (uint*)gi_cell_words(params->gi_cells, params->gi_count) +
                           (cell & ~(k_gi_bucket - 1u)) * k_gi_cell_words;
      if (age > k_gi_max_age) {
        expired = true;
      } else if (gi_evict_age(params->gi_flags) != 0u && age > gi_evict_age(params->gi_flags) &&
                 (bucket[0] >> 16) == gi_pressure_stamp(gi_now(params))) {
        evicted = true;
      }
      if (expired || evicted) {
        keys[cell] = 0u;
        // The first word keeps the bucket's pressure (its high half) and loses the cell's spread.
        words[0] &= 0xffff0000u;
        for (uint i = 1u; i < k_gi_cell_words; ++i) words[i] = 0u;
      } else {
        kept = true;
        young = (words[7] >> 16) < k_gi_young;
      }
    } else {
      const float3 frame_mean = float3(words[3], words[4], words[5]) / (k_gi_fixed * float(n));
      const uint previous = words[7] >> 16;
      // The history: 256 samples, or — for a cell that takes more than sixteen a frame, as every
      // coarse level of the ladder does — `k_gi_history_frames` frames of them. Until stage 5 a
      // cell that took over 256 samples in a frame kept none of its past (the rate below was 1),
      // so the coarse levels, which are what a filling surface, a crown's leaf-sized cells and a
      // bounce's hit read, were a fresh estimate every frame: quiet each, and flickering.
      //
      // **A foliage cell remembers `k_gi_crown_history_frames`** (stage 8). A face's cell is read
      // by the few pixels of its own patch, and its neighbours' means move independently, so
      // sixteen frames of memory show as grain. A crown's cell is two levels up and has no face:
      // every pixel of a far crown reads the same few cells, and each frame's step of their
      // means — a frame's share of sixteen — moved the whole crown together, which the eye reads
      // as flicker (0.136 of an 8-bit step a frame over far crowns against main's 0.076). What it
      // holds is the light outside the crown's own shade: it follows the sun and the sky, which
      // reach the picture the same frame through the harmonics the ratio multiplies, and the
      // bounce off what stands round the tree, which moves over minutes. So it has no use for a
      // short memory, and takes four times the faces'.
      const uint frames = crown_cell ? k_gi_crown_history_frames : k_gi_history_frames;
      const uint cap = max(k_gi_max_samples, min(n * frames, 0xffffu));
      // **R171's third leg: a face's cell remembers longer while its light holds still**
      // (gfx::gi_memory_fold, the same arithmetic): up to sixteen times today's history, under the
      // field's full mark; a foliage cell keeps its own rule.
      const bool memory = !crown_cell && (params->gi_flags & k_gi_memory) != 0u;
      const uint ceiling = memory && cap < k_gi_memory_count_max
                               ? min(cap * k_gi_memory_times, k_gi_memory_count_max)
                               : cap;
      // The fourth leg (gfx::k_gi_memory_ramp): past today's history the count grows by half a
      // frame's samples, so a cut's or a walk-in's unsettled first frames are forgotten faster.
      // The fifth leg: in a fold that holds (`k_gi_step_hold`: the pre-roll's steps and the frames
      // just after a load or a cut, whose samples are the bounce's first rounds) the count does not
      // grow past today's history at all; a cell that already remembers longer keeps what it has.
      const bool hold = (g_push.gi_step_flags & k_gi_step_hold) != 0u;
      const uint grow =
          memory && previous >= cap ? (hold ? 0u : max(n / k_gi_memory_ramp, 1u)) : n;
      const uint total = max(min(previous + grow, ceiling), min(previous + n, cap));
      // The count is sixteen bits, and a cell that takes over 4,095 a frame — a crown's coarse
      // cell, whose samples count in sixteenths (stage 7) — would fill it in under sixteen
      // frames and then remember only what fits (three frames at 24,000 a frame, and the still
      // picture's change between frames half as large again). A count that has filled the field
      // stands for the whole history: the rate is then a frame's share of sixteen
      // (gfx::gi_history_rate).
      const uint full = max(k_gi_max_samples, n * frames);
      const float short_rate = float(n) / float(previous >= 0xffffu ? full : min(previous + n, cap));
      // The fourth leg: told that a coarser cell sees its light moving, this frame at today's rate.
      const float long_rate = float(n) / float(previous >= 0xffffu ? full : total);
      const float rate = memory && follow ? max(long_rate, short_rate) : long_rate;
      followed = memory && follow && short_rate > long_rate;
      const float3 old_mean = float3(f16tof32(words[6] & 0xffffu), f16tof32(words[6] >> 16),
                                     f16tof32(words[7] & 0xffffu));
      float3 mean = previous == 0u ? frame_mean : lerp(old_mean, frame_mean, rate);
      // The short mean, at today's history, in the second word's high half (its lowest bit the
      // fourth leg's flag).
      const float short_old = f16tof32((words[1] >> 16) & 0x7ffeu);
      const float short_mean = previous == 0u ? gi_luminance(frame_mean)
                                              : lerp(short_old, gi_luminance(frame_mean), short_rate);
      // **R171: the cell's spread, measured between frames** (gfx::gi_spread_fold, the same
      // arithmetic): `n (m_frame - m)^2` with the history's own variance taken out, averaged at
      // `n / previous`, scaled at the cap to what the exponential average's variance is, in the
      // first word's low half (its high half is the bucket's pressure, which only the sample pass
      // writes). Nothing for a cell's first frame.
      float spread = 0.0;
      if (previous != 0u) {
        const float d = gi_luminance(frame_mean) - gi_luminance(old_mean);
        const float nf = float(n);
        const float pf = float(previous);
        const float tf = float(total);
        const float at_cap = previous + n > total ? tf / (2.0 * tf - nf) : 1.0;
        const float estimate = nf * d * d * (pf / (pf + nf)) * at_cap;
        const float before = f16tof32(words[0] & 0xffffu);
        spread = min(before + (estimate - before) * min(nf / pf, 1.0), 65504.0);
      }
      // The test: the long mean against the short one, in the band the short mean's own noise
      // makes (a sample's variance from the measured spread, over 2 cap - n); out of it, or told
      // by a coarser cell of a ladder through this one, back to today's history at once, from the
      // short mean's level.
      // The fourth leg: only a cell taking k_gi_test_samples a frame tests itself (an own cell's
      // chance let-go was a blob a cell wide), and one between k_gi_follow_sigmas and the four
      // that let it go says its light is moving, for the finer cells of its ladders.
      bool changed = false;
      bool following = false;
      if (memory && previous != 0u && n >= k_gi_test_samples && spread > 0.0) {
        const float nf = float(n);
        const float tf = float(total);
        const float sample = previous + n > total ? spread * (2.0 * tf - nf) / tf : spread;
        const float var_short = sample / (2.0 * float(cap) - nf);
        const float apart = gi_luminance(mean) - short_mean;
        changed = apart * apart > k_gi_change_sigmas * k_gi_change_sigmas * var_short;
        following = apart * apart > k_gi_follow_sigmas * k_gi_follow_sigmas * var_short;
      }
      uint count = total;
      const uint back = cap / k_gi_memory_back;
      if (memory && (drop || changed) && previous > back) {
        const float lum_old = gi_luminance(old_mean);
        const float3 base = lum_old > 0.0 ? old_mean * (short_old / lum_old) : float3(short_old);
        mean = lerp(base, frame_mean, float(n) / float(back + n));
        count = back + n;
        let_go = true;
      }
      words[1] = (words[1] & 0xffffu) | ((f32tof16(short_mean) & 0x7ffeu) << 16) |
                 (changed ? k_gi_cell_changed : 0u) | (following ? k_gi_cell_following : 0u);
      words[0] = (words[0] & 0xffff0000u) | (f32tof16(spread) & 0xffffu);
      // The fourth leg (gfx::gi_half_unbiased): under the memory the long mean is rounded to its
      // halves without a bias, by a chance drawn from the cell's own words, so its small steps are
      // kept in expectation; rounded to nearest they were lost downwards and kept upwards on skewed
      // samples, and the indirect light's level rose (+9 % simulated, 0.2 to 1.8 % on the GPU).
      uint mean_rg = f32tof16(mean.r) | (f32tof16(mean.g) << 16);
      uint mean_b = f32tof16(mean.b) & 0xffffu;
      if (memory) {
        const uint h = gi_round_hash(words[3], words[4], words[5] ^ (n << 8), words[6] ^ words[7]);
        const float k = 1.0 / 1024.0;
        mean_rg = gi_half_unbiased(mean.r, float(h & 0x3ffu) * k) |
                  (gi_half_unbiased(mean.g, float((h >> 10) & 0x3ffu) * k) << 16);
        mean_b = gi_half_unbiased(mean.b, float((h >> 20) & 0x3ffu) * k);
      }
      words[2] = 0u;
      words[3] = 0u;
      words[4] = 0u;
      words[5] = 0u;
      words[6] = mean_rg;
      words[7] = mean_b | (min(count, 0xffffu) << 16);
      kept = true;
      young = count < k_gi_young;
    }
  }
  // The young claims are a step's: cleared here for the next one of the frame (the header's
  // counts are cleared behind the frame's last fold, by the renderer).
  if (cell == 0u) ((uint*)params->gi_cells)[k_gi_ray_count] = 0u;
  if ((g_push.gi_step_flags & k_gi_step_count) == 0u) return;
  Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
  const uint kept_count = WaveActiveCountBits(kept);
  const uint young_count = WaveActiveCountBits(young);
  const uint evicted_count = WaveActiveCountBits(evicted);
  const uint expired_count = WaveActiveCountBits(expired);
  const uint let_go_count = WaveActiveCountBits(let_go);
  const uint followed_count = WaveActiveCountBits(followed);
  if (WaveIsFirstLane()) {
    if (let_go_count != 0u) header[k_gi_stat_let_go].add(let_go_count);
    if (followed_count != 0u) header[k_gi_stat_followed].add(followed_count);
    if (kept_count != 0u) header[k_gi_stat_cells].add(kept_count);
    if (young_count != 0u) header[k_gi_stat_young_cells].add(young_count);
    if (evicted_count != 0u) header[k_gi_stat_evicted].add(evicted_count);
    if (expired_count != 0u) header[k_gi_stat_expired].add(expired_count);
  }
}
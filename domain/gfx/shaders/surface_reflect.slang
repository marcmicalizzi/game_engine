// **A smooth surface reflects the scene** (docs/subsystems/renderer.md, "Reflections on smooth
// surfaces"; roadmap R71). Until then only water traced a reflection ray, and every other surface
// took its specular share of the ambient: the sky's harmonics at its normal, a flat tint on
// curtain-wall glass at roughness 0.06 with no horizon, no neighbour and no glint.
//
// **Which pixels trace.** By the material's own numbers, never its name: a pixel of a material that
// is not water, not the ground's layers and not foliage, whose roughness (after the normal map's
// variance) is under `k_reflect_roughness_end`, and whose reflected share — the BSDF's own
// `brdf_env_specular` at this view, times the fade below — is over `k_reflect_min_share` in some
// channel. Glass, polished stone and metal alike.
//
// **One ray along the mirror direction, deterministic.** A frame is right by itself here, with no
// temporal pass behind it, so the form is the one that needs none: the view reflected off the
// shading normal, one ray, no jitter. It is right where the lobe is narrower than what the ray's
// hit would resolve: GGX at alpha = roughness^2 falls to half its peak at tan(theta_h) = 0.644
// alpha, so the reflected lobe's half width at half maximum is about 1.29 roughness^2 radians —
// **0.74 degrees at roughness 0.10**, where the ray replaces the ambient wholly, and **2.9 degrees
// at 0.20**, where it has faded out: in between the pixel is the ambient and the ray mixed
// linearly in roughness, so a surface over the band draws what it drew before. A glossy cone (a
// lobe of several rays, or one ray against a prefiltered hit) is the later stage: renderer.md says
// what it needs.
//
// **What the ray meets.** The frame's top-level structure with the shadow rays' masks
// (`trace_scene_hit`, hit_shade.slang), out to `k_surface_reflect_m`; where the frame keeps casters,
// the renderer adds the **eye's shell** (renderer's surface_reflect.h) so that what stands behind
// the eye within the shell's radius — the facade across the street, a car at the kerb — is in it.
// **The hit** is `shade_hit` as the water takes it, its sun shadow traced at every pixel (a mirror
// shows a checkerboard the water's ripples hide), then seen through the air along the ray. A
// reflection seen in a reflection takes the hit's own ambient and sky: no second ray.
//
// **A second ray attaches here** (R235, glass seen through): `surface_trace` takes any origin and
// direction and returns what the ray met, shaded and seen through the air, or the caller's miss.
// A refracted or transmitted view calls it with its own direction and its own miss.
//
// Included by visibility_resolve.slang with RESOLVE_RAY_SHADOWS: the ray-traced modules alone, and
// in them every line below sits behind `k_scene_reflect`, a specialization constant a pipeline sets
// only where its scene has such a material (`gfx::k_spec_scene_reflect`), so the driver folds the
// branch out of every other scene's resolve before it allocates a register.

#ifndef RESOLVE_WATER
#include "hit_shade.slang"  // the water modules have it through water_reflect.slang
#endif

static const uint k_shadow_surface_reflect = 1u << 23;             // gfx::k_shadow_surface_reflect
static const uint k_shadow_surface_reflect_diagnostic = 1u << 24;  // ..._diagnostic
static const float k_reflect_roughness_full = 0.10;   // gfx::k_reflect_roughness_full
static const float k_reflect_roughness_end = 0.20;    // gfx::k_reflect_roughness_end
static const float k_reflect_min_share = 1.0 / 256.0;  // gfx::k_reflect_min_share
static const float k_surface_reflect_diagnostic_scale = 1.0e9;
// The ray's reach, the water's (gfx::k_water_reflect_m): what a facade or a lake reflects past it is sky.
static const float k_surface_reflect_m = 4000.0;

// gfx::k_spec_scene_reflect: true only where the pipeline's scene has a material under
// `k_reflect_roughness_end` and the frame may trace (renderer's `resolve_specialization`).
[vk::constant_id(71)] const bool k_scene_reflect = false;

// The ray replaces the ambient by this much: 1 to `k_reflect_roughness_full`, 0 from
// `k_reflect_roughness_end`, linear between.
float surface_reflect_weight(float roughness) {
  return saturate((k_reflect_roughness_end - roughness) /
                  (k_reflect_roughness_end - k_reflect_roughness_full));
}

// **A distance past which no mirror ray is traced** (R253; renderer.md, "A distance past which no
// mirror ray is traced"; gfx/reflect_cut.h, which this mirrors): gfx::k_spec_reflect_cut, the cut
// in whole metres from the eye, 0 where no pipeline sets it, which is the default: every line
// behind it then folds away and every smooth pixel traces.
[vk::constant_id(253)] const uint k_reflect_cut_m = 0u;
static const float k_reflect_cut_fade = 0.25;  // gfx::k_reflect_cut_fade (SOURCE-OWED there)

// The ray's share at `distance_m` from the eye (gfx::reflect_cut_weight): 1 to three quarters of
// the cut, 0 from the cut on. Asked only where the cut is over 0.
float surface_reflect_near(float distance_m) {
  const float cut = float(k_reflect_cut_m);
  return saturate((cut - distance_m) / (cut * k_reflect_cut_fade));
}

// Whether a material may trace at all: the surface class — not water, not the ground's layers
// (each has its own reflection or none), not foliage (its branch is its own) — with
// `k_material_may_reflect`, which the upload sets where the roughness factor times the least its
// map can give is under the end (gfx::set_may_reflect). (512 is `k_material_terrain_layers`,
// which only the terrain modules declare; 0xFF000000 the foliage byte.)
static const uint k_material_may_reflect = 1u << 19;  // gfx::k_material_may_reflect
bool surface_reflect_material(ResolveMaterial material) {
  return (material.flags & (k_material_water | 512u | 0xFF000000u)) == 0u &&
         (material.flags & k_material_may_reflect) != 0u;
}
// A mirror direction is brought up to at least this far over the surface's geometric plane (the
// sine of 0.57 degrees): a normal map tilted past the view sends it under, and the pixel then
// grazes the plane, continuous with its neighbours, instead of dropping to the ambient.
static const float k_reflect_graze = 0.01;

// This view's pixel angle: a ray's width a metre of its whole path, as the water's.
float surface_pixel_angle(ResolveParams* params) {
  const float p11 = length(params->view_proj[1].xyz);
  return 2.0 / max(p11 * float(params->height), 1e-6);
}

// What a ray met, shaded by `shade_hit` and seen through the air along the ray; `footprint_m` is
// the ray's width at the hit (the texture level).
float3 surface_seen_at(ResolveParams* params, RayDesc ray, SceneHit hit, float footprint_m) {
  const float3 dir = ray.Direction;
  float3 radiance = shade_hit(params, ray, hit, footprint_m, true, 0u);
  if (params->sky_params != 0) {
    SkyParams* sky_params = (SkyParams*)params->sky_params;
    float3 inscatter = float3(0.0);
    float transmittance = 1.0;
    sky_aerial(sky_params, dir, hit.t, inscatter, transmittance);
    radiance = radiance * transmittance + inscatter;
  }
  return radiance;
}

// The same for a ray a pixel wide: `path_m` is the eye's distance to the ray's origin, which with
// the ray's length and the pixel's angle gives its width at the hit.
float3 surface_seen(ResolveParams* params, RayDesc ray, SceneHit hit, float path_m) {
  return surface_seen_at(params, ray, hit, surface_pixel_angle(params) * (path_m + hit.t));
}

// ---- a reflection's far field (R260; docs/experiments/reflection-reach.md, "The far field") ----
//
// The frame's structures hold what its views, lights' sweeps and the eye's shell hold, so past the
// shell a pane's ray meets nothing of what no view keeps. The far field is a second top-level
// structure of every rigid instance of the scene at one coarse cut of its own, built once at load
// (renderer's reflect_far.h). **The hand-off is by distance along the ray**: the frame's structures
// answer inside the eye's shell (`far_from_m`, the frame's own shell, so the two fields meet with
// no gap), and a ray that met nothing there, or met something only past it, is traced on against
// the far field from where it leaves the shell (and no nearer its pane than `far_self_m`, so a pane
// far from the eye never meets the coarse copy of its own facade beside it) up to the frame's hit
// or `far_reach_m`. A far hit wins only where it is nearer than the frame's hit, and where it is the
// same instance only when it is nearer by more than the cut's band (`far_self_m`): within the band
// it is the coarse copy of the frame's finer hit, which is kept; past it, a part of the instance
// the frame's structures do not hold (a near wall outside every view), which wins.
// `sine` is the ray's sine over its pane's geometric plane: the margin from the pane is
// `far_self_m` over it (floored at 0.1), so a grazing ray climbs the cut's error before the far
// field may answer (reflection-reach.md, "The far field").
static const uint k_shadow_surface_far = 1u << 27;  // gfx::k_shadow_surface_far

void surface_far(ResolveParams* params, RayDesc ray, float sine, inout bool met,
                 inout SceneHit hit) {
  // Where the ray leaves the eye's ball of `far_from_m`: the larger root of |o + t d - e| = D.
  const float3 rel = ray.Origin - params->camera.xyz;
  const float b = dot(rel, ray.Direction);
  const float disc = b * b - (dot(rel, rel) - params->far_from_m * params->far_from_m);
  const float leave = disc > 0.0 ? max(-b + sqrt(disc), 0.0) : 0.0;
  RayDesc far_ray = ray;
  far_ray.TMin = max(leave, params->far_self_m / max(sine, 0.1));
  far_ray.TMax = met ? min(hit.t, params->far_reach_m) : params->far_reach_m;
  hit.far_shadow = true;  // the frame's hit, if it stands, takes the far field's sun ray too
  if (!(far_ray.TMax > far_ray.TMin)) return;
  SceneHit far_hit;
  if (!trace_far_hit(params, far_ray, far_hit)) return;
  if (met && far_hit.instance_id == hit.instance_id && hit.t - far_hit.t < params->far_self_m)
    return;
  far_hit.far = true;
  far_hit.far_shadow = true;
  hit = far_hit;
  met = true;
}

// What a ray from `origin` along `dir` meets within `k_surface_reflect_m`, as `surface_seen` shades
// it, or `miss`. `met` says which. `sine`: `dir`'s over the pane's geometric plane (`surface_far`).
float3 surface_trace(ResolveParams* params, float3 origin, float3 dir, float sine, float path_m,
                     float3 miss, out bool met) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = dir;
  ray.TMin = 0.0;
  ray.TMax = k_surface_reflect_m;
  SceneHit hit;
  met = trace_scene_hit(params, ray, hit);
  if ((params->shadow_flags & k_shadow_surface_far) != 0u) surface_far(params, ray, sine, met, hit);
  if (!met) return miss;
  return surface_seen(params, ray, hit, path_m);
}

// The rays this frame's resolve traced off smooth surfaces, one u32 behind the capped lights'
// pixels (`light_cap_count`, the visible list's padding word), counted a wave at a time by a lane
// that is not a helper.
void surface_reflect_count(ResolveParams* params) {
  if (params->light_cap_count == 0 || IsHelperLane()) return;
  const uint n = WaveActiveCountBits(true);
  if (WaveIsFirstLane()) InterlockedAdd(*(uint*)(params->light_cap_count + 4u), n);
}

// The radiance the pixel's specular share takes in place of `ambient`: the scene along the mirror
// direction where the pixel traces, mixed with `ambient` by the fade; `ambient` itself where it
// does not. `share` is the pixel's `brdf_env_specular`. `traced` says whether the pixel took its
// mirror direction: a ray left, or R253's cut gave it the sky alone.
float3 surface_reflection(ResolveParams* params, Surface s, BrdfSurface surface, float3 share,
                          float ray_bias, float3 ambient, out bool traced) {
  traced = false;
  if ((params->shadow_flags & k_shadow_surface_reflect) == 0u || params->scene == k_no_scene) {
    return ambient;
  }
  // The fade in roughness, and over the floor: the weight rises from zero where the reflected share
  // is the floor to whole at twice it, so a pixel either side of the floor differs by what the ray
  // brings at a weight near zero, never by the floor's whole step.
  const float faded = surface_reflect_weight(surface.roughness);
  const float reach = faded * max(share.r, max(share.g, share.b));
  if (!(reach > k_reflect_min_share)) return ambient;
  const float w = faded * saturate((reach - k_reflect_min_share) / k_reflect_min_share);
  float3 r = reflect(-surface.view, surface.normal);
  // A shading normal tilted past the view can send the mirror under the surface: it is brought up
  // to graze the geometric plane, so the picture stays continuous across the pixels it happens on.
  const float under = dot(r, s.geometric);
  if (under < k_reflect_graze) r = normalize(r + s.geometric * (k_reflect_graze - under));
  float3 miss;
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    miss = sky_environment(sky, (SkyFrame*)sky->frame, r);
  } else {
    miss = environment_radiance(params->sky.rgb,
                                ground_radiance(params->sky.rgb, params->ground.rgb, params->sun),
                                r);
  }
  traced = true;
  // R253: at the cut and past it no ray leaves and the pixel takes the miss, the sky alone. It
  // still says `traced`, so its share is added past the occlusion map as its nearer neighbour's is:
  // were it not, the map would step at the cut.
  float near_share = 1.0;
  if (k_reflect_cut_m != 0u) {
    near_share = surface_reflect_near(length(s.position - params->camera.xyz));
    if (!(near_share > 0.0)) return lerp(ambient, miss, w);
  }
  surface_reflect_count(params);
  bool met = false;
  float3 seen = surface_trace(params, s.position + s.geometric * ray_bias, r,
                              dot(r, s.geometric), length(s.position - params->camera.xyz),
                              miss, met);
  if ((params->shadow_flags & k_shadow_surface_reflect_diagnostic) != 0u) {
    return float3(met ? 0.0 : 1.0, met ? 1.0 : 0.0, 0.0) * k_surface_reflect_diagnostic_scale;
  }
  // The fade to that sky over the cut's last quarter; nearer than it `seen` is left as it is, not
  // mixed at a weight of one, so those pixels hold the bytes they have with no cut.
  if (k_reflect_cut_m != 0u && near_share < 1.0) seen = lerp(miss, seen, near_share);
  return lerp(ambient, seen, w);
}

// ---- glass seen through (R235; renderer.md, "Glass seen through") ------------------------------
//
// A thin-walled pane (`KHR_materials_transmission`, no volume) gives up t of its diffuse to what lies
// behind it (brdf.slang, `brdf_transmitted_share`), which one ray finds **straight through the
// pane**, along the view: a thin wall offsets the view by its thickness times a refraction's sine,
// under a centimetre for a 6 mm pane at any angle, and bends none of it. The ray leaves from the far
// side of the pane's plane and meets what a reflection's ray meets (`trace_scene_hit`, the frame's
// structures with the eye's shell). A surface it meets that is itself seen through — decided by its
// transmission alone — is **passed**, tinted by its record (`hit_pane_tint`), in at most
// `k_transmit_rays` traces: a box pane's far face, a second box pane's two faces, and the fourth
// trace, which shades **whatever it meets as an opaque surface**, a fifth pane face included. Only a
// ray that meets nothing takes the sky: the sky inside a building is the most wrong answer there is.
// Every line sits behind `k_scene_transmit`, so a scene with no such material folds them out at the
// driver's compile.
static const uint k_shadow_surface_transmit = 1u << 25;  // gfx::k_shadow_surface_transmit
static const uint k_transmit_rays = 4u;
[vk::constant_id(235)] const bool k_scene_transmit = false;  // gfx::k_spec_scene_transmit

// The share of a material's diffuse that is seen through (0..1): the surface class with the bit, its
// factor from `uv_offset.w`, in a frame that traces it; zero for anything else.
float surface_transmission(ResolveParams* params, ResolveMaterial material) {
  if (!k_scene_transmit || (params->shadow_flags & k_shadow_surface_transmit) == 0u) return 0.0;
  if ((material.flags & (k_material_water | 512u | 0xFF000000u | k_material_transmits)) !=
      k_material_transmits)
    return 0.0;
  return saturate(material.uv_offset.w);
}

// What a through ray met, as a pane: true where it is seen through (its transmission over zero, and
// nothing else), with the tint it passes — its base colour factor times its factor, times what of it
// is not metal, less its dielectric's face-on reflectance. The metallic part is the factor times the
// metallic-roughness map's B, as the pixel's own shading takes it, read at the map's coarsest level
// (a passed face is shaded by no light, so a single texel's detail would buy nothing): an exporter's
// glass is a factor left at 1 over a map whose B is 0, and the factor alone made it a metal that
// passes nothing. The base colour's map is not read (a later stage).
bool hit_pane_tint(ResolveParams* params, RayDesc ray, SceneHit hit, out float3 tint) {
  tint = float3(0.0);
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const uint visible_index =
      hit_visible_entry(params->hit_entries, params->instances, hit.geometry, hit.instance_id);
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               hit.instance_id, is_static);
  const InstanceDesc instance = instances[entry.x];
  const ResolveMaterial material = tinted_material_of(geo, instance, entry.y);  // R261
  const float t = surface_transmission(params, material);
  if (!(t > 0.0)) return false;
  float metallic = material.emissive.w;
  if (material.metallic_roughness_texture != k_no_texture && metallic > 0.0) {
    const TriangleFetch tri =
        fetch_triangle(geo, instance, visible_index, entry.y, hit.primitive & 0xff);
    const Surface surf = surface_at(geo, instance, tri,
                                    float3(1.0 - hit.bary.x - hit.bary.y, hit.bary.x, hit.bary.y),
                                    ray.Origin);
    const float2 surface_uv =
        surf.uv + terrain_uv_offset(instance, params->terrain_uv_x0_mm, params->terrain_uv_z0_mm,
                                    params->terrain_uv_per_mm);
    const float2 uv = material_uv(material, surface_uv * material.uv_scale);
    const uint mr_sampler = slot_sampler(material, material.samplers_mr_normal, 0);
    metallic *= g_textures[NonUniformResourceIndex(material.metallic_roughness_texture)]
                    .SampleLevel(g_samplers[NonUniformResourceIndex(mr_sampler)], uv, 16.0)
                    .b;
  }
  const float f0 = brdf_dielectric_f0_max(material_specular(material));
  tint = saturate(material.albedo.rgb) * (t * (1.0 - saturate(metallic)) * (1.0 - f0));
  return true;
}

// The radiance behind the pane that comes through it towards the eye: the through ray's, mixed with
// `behind` (the hemisphere behind the pane) by the reflection's fade in roughness, so a frosted pane
// glows with the light behind it rather than showing a picture.
float3 surface_through(ResolveParams* params, Surface s, BrdfSurface surface, float ray_bias,
                       float3 behind) {
  const float w = surface_reflect_weight(surface.roughness);
  if (!(w > 0.0) || params->scene == k_no_scene) return behind;
  const float3 dir = -surface.view;
  const float3 toward_eye = dot(s.geometric, surface.view) >= 0.0 ? s.geometric : -s.geometric;
  RayDesc ray;
  ray.Origin = s.position - toward_eye * ray_bias;
  ray.Direction = dir;
  ray.TMin = 0.0;
  ray.TMax = k_surface_reflect_m;
  const float path_m = length(s.position - params->camera.xyz);
  float3 tint = float3(1.0);
  float3 seen = float3(0.0);
  for (uint pass = 0u; pass < k_transmit_rays; ++pass) {
    SceneHit hit;
    if (!trace_scene_hit(params, ray, hit)) {
      // Nothing along the ray: the sky (or the stand-in's environment) in its direction.
      if (params->sky_params != 0) {
        SkyParams* sky = (SkyParams*)params->sky_params;
        seen = sky_environment(sky, (SkyFrame*)sky->frame, dir);
      } else {
        seen = environment_radiance(
            params->sky.rgb, ground_radiance(params->sky.rgb, params->ground.rgb, params->sun), dir);
      }
      break;
    }
    float3 pane;
    if (pass + 1u < k_transmit_rays && hit_pane_tint(params, ray, hit, pane)) {
      tint *= pane;
      if (!any(tint > float3(0.0))) break;  // a metal pane: nothing comes through it
      ray.TMin = hit.t + ray_bias;  // past the pane, from the same origin: the air is the whole path
      continue;
    }
    // Not a pane, or the last trace: shaded as an opaque surface, whatever it is.
    seen = surface_seen(params, ray, hit, path_m);
    break;
  }
  return lerp(behind, tint * seen, w);
}

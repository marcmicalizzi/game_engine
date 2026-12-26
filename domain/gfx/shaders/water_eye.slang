// **What an eye under a body's surface sees** (roadmap W370; docs/subsystems/water.md, "An eye under
// the water"; the grounding, docs/experiments/underwater-view-grounding.md). Included by
// visibility_resolve.slang's water modules after the open sea's plane, whose `open_water_ray` it
// takes; no bindings and no entry points of its own.
//
// The host answers once a frame whether the eye stands in a body's water, in which body and how far
// under its level (renderer/water_eye.h; `ResolveParams::eye_water_*`). With the eye in water a
// pixel is one of three:
//   1. **the surface from below** (`water_eye_ceiling`): the body's own water pixel at the waves'
//      normal, or, where the ray meets the level before anything the buffer holds, the level's
//      point at the body's wave normal. Inside the critical angle (Snell's window) the sky along
//      the refracted ray by 1 - R, and the water's own light by R; outside it that light alone;
//   2. **a surface under the level** (`water_eye_surface`): its own material in the light the water
//      lets down to it, the ground by the volume tier's bed rule and anything else by the refracted
//      hit's (water_refract.slang);
//   3. **nothing** (`water_eye_empty`, level or down): the water's own light.
// Each is then dimmed by Beer–Lambert over the eye's path to it, with the light the water scatters
// towards the eye along that path added (`water_eye_path`). The numbers are the volume tier's own,
// read from the body's optics, so the medium from below is the medium from above.
//
// **Units.** Radiance in water is n² times the same light's in air, and a camera behind a flat port
// divides by n² again; the volume tier's radiance under the surface already leaves the factor out
// (`water_volume`: what comes up is weighed by 1 - F alone). So neither is written: the window's
// sky is (1 - R) times the sky, and nothing steps in brightness as the eye crosses the surface.
//
// Mirrored in double by domain/gfx/tests/water_reference.h (`eye_*`): change one and the other in
// the same commit.
#ifndef ENGINE_WATER_EYE_SLANG
#define ENGINE_WATER_EYE_SLANG

// gfx::k_spec_water_underwater. False unless a pipeline sets it, which only
// `renderer.water.underwater` (off) does: every branch below is then the constant's, and the
// driver's compile drops them all.
[vk::constant_id(370)] const bool k_water_underwater = false;

// gfx::k_eye_water_instance_shift: the body's scene instance plus one, above the two flags.
static const uint k_eye_water_instance_shift = 2u;
// A segment this many extinction lengths or fewer is gathered at its middle (`water_eye_gather`).
static const float k_water_eye_thin = 0.01;

// Whether this frame's pixels are seen through water: the switch, the host's answer with the body
// named, the eye under the level (inside the host's band over it the frame is drawn dry), and none
// of the measurement forms that draw something other than the picture.
bool water_eye_active(ResolveParams* params) {
  if (!k_water_underwater) return false;
  if (params->mode != 3 || !resolve_water_tier() || diagnosed(k_diagnose_water_pixels) ||
      stop_skips(k_stop_water) || g_count || wet_counting())
    return false;
  return (params->eye_water_flags & k_eye_water_in) != 0u &&
         (params->eye_water_flags >> k_eye_water_instance_shift) != 0u &&
         params->eye_water_depth_m > 0.0;
}

// The scene instance of the body the eye is in; only under `water_eye_active`.
uint water_eye_instance(ResolveParams* params) {
  return (params->eye_water_flags >> k_eye_water_instance_shift) - 1u;
}

// The body's water and the light that enters it at one point of its surface.
struct WaterEyeMedium {
  float3 extinction;    // along the eye's path, per metre
  float3 down;          // along the light's way down: the same, or 0 in the low tier
  float3 scattering;    // per metre; 0 in the low tier
  float transmission;   // WaterOptics::transmission
  float3 deep;          // the low tier's light of deep water, in place of the scattering
  float3 sun_in;        // the sun's beam as it enters the water, normal to it, unshadowed
  float3 sky_in;        // the sky's light through a level top
  float3 l;             // towards the sun, under the surface
  float cos_l;
};

// The medium of the eye's body with the light at `top`, a point of its surface in the frame's
// space. The volume tier's from the body's optics; the low tier, which has none, fogs to its `deep`
// colour at the rate its own branch absorbs by (3 / depth_fade, `water_radiance`) and dims nothing
// on the way down, as that branch does not.
WaterEyeMedium water_eye_medium(ResolveParams* params, float3 top) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const uint index = instances[water_eye_instance(params)].material_base;
  ResolveMaterial* materials = (ResolveMaterial*)geometry_of(params).materials;
  const ResolveMaterial material = materials[index];
  const float3 up = float3(0.0, 1.0, 0.0);
  SkyParams* sky = (SkyParams*)params->sky_params;
  float3 sun = float3(0.0);
  float3 ambient;
  if (params->sky_params != 0) {
    if (params->sun.y > 0.0)
      sun = sky_light_at(sky, top, params->sun.xyz, sky->sun_illuminance.rgb);
    ambient = sky_ambient((SkyFrame*)sky->frame, up);
  } else {
    if (params->sun.y > 0.0) sun = float3(params->sun.w);
    const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
    ambient = ambient_radiance(params->sky.rgb, ground, up);
  }
  Surface s;
  s.position = top;
  s.normal = up;
  s.geometric = up;
  s.uv = float2(0.0, 0.0);
  ambient = water_scene_ambient(params, s, up, ambient);  // W161, as the volume tier's
  WaterEyeMedium m;
  m.l = water_sun_under(params->sun.xyz, m.cos_l);
  m.sun_in = water_sun_in(params->sun.xyz, sun, m.cos_l);
  m.sky_in = ambient * k_wet_diffuse_in;
  if ((material.flags & k_material_water_volume) != 0) {
    const WaterOptics o = water_optics_of(materials[index + 1]);
    m.extinction = o.extinction;
    m.down = o.extinction;
    m.scattering = o.scattering;
    m.transmission = o.transmission;
    m.deep = float3(0.0);
  } else {
    const WaterParams w = water_of(material);
    m.extinction = float3(3.0 / max(w.depth_fade, 1e-3));
    m.down = float3(0.0);
    m.scattering = float3(0.0);
    m.transmission = 1.0;
    m.deep = w.deep * (sun * (max(params->sun.y, 0.0) / k_brdf_pi) + ambient);
  }
  return m;
}

// The light a path gathers in one channel: the integral over u from 0 to `s` of
// exp(-sigma (k (d0 + u mu) + u)), the light at depth d0 + u mu having come k times that depth
// through the water and what it scatters u back to the eye. In closed form
// (e^-e0 - e^-e1) / a, with a = sigma (1 + k mu) and the exponents at the two ends. `mu` is the
// depth gained a metre, negative looking up, where a may be zero or below: the form holds at either
// sign, and near zero, where it is a difference of near equals, the segment is taken at its middle.
// The exponents are kept and never a quotient of exponentials, so nothing overflows while the
// path stays under the level. `water_volume`'s own integral is this one at d0 = 0, mu >= 0.
float water_eye_gather(float sigma, float k, float d0, float mu, float s) {
  const float e0 = sigma * k * d0;
  const float a = sigma * (1.0 + k * mu);
  const float e1 = e0 + a * s;
  if (abs(a * s) < k_water_eye_thin) return s * exp(-0.5 * (e0 + e1));
  return (exp(-e0) - exp(-e1)) / a;
}
float3 water_eye_gather3(float3 sigma, float k, float d0, float mu, float s) {
  return float3(water_eye_gather(sigma.x, k, d0, mu, s), water_eye_gather(sigma.y, k, d0, mu, s),
                water_eye_gather(sigma.z, k, d0, mu, s));
}

// The light the water sends towards the eye along `s` metres from depth `d0`, the depth growing by
// `mu` a metre: single and isotropic scattering of the sun's beam and the sky's light, unshadowed,
// `water_volume`'s term. The low tier's is its deep colour as the path hides what is behind.
float3 water_eye_scatter(WaterEyeMedium m, float d0, float mu, float s) {
  const float3 sun = m.sun_in * (1.0 / k_water_four_pi) *
                     water_eye_gather3(m.extinction, 1.0 / m.cos_l, d0, mu, s);
  const float3 sky =
      m.sky_in * 0.25 * water_eye_gather3(m.extinction, k_water_diffuse_path, d0, mu, s);
  return m.scattering * (sun + sky) + m.deep * (float3(1.0) - exp(-m.extinction * s));
}

// `radiance` as the eye, `d0` under the level, sees it over `s` metres of water.
float3 water_eye_path(WaterEyeMedium m, float3 radiance, float d0, float mu, float s) {
  return radiance * exp(-m.extinction * s) + water_eye_scatter(m, d0, mu, s);
}

// **The surface seen from below.** `ray` (unit) meets it `t` metres from the eye, its normal `n`
// turned to the air's side here: a live body drawn without its live read (the low tier, a grid that
// is not claimed) hands over its triangle's normal turned to the eye, which from below is down, and
// no water surface the resolve draws leans past the vertical. Snell from water to air,
// sin θt = n sin θi: past the critical angle, asin(1 / n) = 48.75 degrees, no ray leaves and the
// reflectance is 1. Under it the reflectance is the air side's at θt, since the Fresnel
// reflectance is unchanged when the two angles are swapped (Mobley, "The Level Sea Surface",
// eq. 5): Schlick's at cos θt, the engine's Fresnel for this surface from above. What is reflected
// is the water's own light along the mirrored ray, from the surface down; the bed and what stands
// in the water are not in the mirror, nor the shore in the window (the sky alone, the owner's
// answer of 2026-12-19). `sky_environment` holds no sun disc.
float3 water_eye_ceiling(ResolveParams* params, float3 ray, float3 n, float t) {
  const float3 top = params->camera.xyz + ray * t;
  const WaterEyeMedium m = water_eye_medium(params, top);
  const float3 up = n.y < 0.0 ? -n : n;
  const float cos_i = clamp(dot(ray, up), k_min_n_dot_v, 1.0);
  const float3 mirrored = ray - (2.0 * cos_i) * up;
  float3 radiance = water_eye_scatter(m, 0.0, abs(mirrored.y), k_water_open_deep);
  const float sin2_t = k_water_ior * k_water_ior * (1.0 - cos_i * cos_i);
  if (sin2_t < 1.0) {
    const float cos_t = sqrt(1.0 - sin2_t);
    float3 leaves = k_water_ior * ray + (cos_t - k_water_ior * cos_i) * up;
    leaves.y = abs(leaves.y);  // a steep wave's rim, as `water_reflected` keeps its own
    float3 above = params->sky.rgb;
    if (params->sky_params != 0) {
      SkyParams* sky = (SkyParams*)params->sky_params;
      above = sky_environment(sky, (SkyFrame*)sky->frame, normalize(leaves));
    }
    radiance = lerp(above, radiance, brdf_f_schlick(float3(k_water_f0), cos_t).x);
  }
  return water_eye_path(m, radiance, params->eye_water_depth_m, -ray.y, t);
}

// Whether the pixel's surface, `from_eye` from the eye, is behind the surface of the water: over
// the level, so that a ray through water meets the level first.
bool water_eye_above(ResolveParams* params, float3 from_eye) {
  return from_eye.y > params->eye_water_depth_m;
}

// **A pixel whose ray meets no surface under the level**: the level's point where the ray rises,
// for a body whose own mesh is not in the buffer there (an empty pixel, the open sea past its
// outline, a windless body whose clusters the cone test dropped, what stands over the level), and
// the water's own light where it does not. Encoded, as every return of the resolve.
float4 water_eye_empty(ResolveParams* params, float2 source, uint2 noise_pixel) {
  const float d0 = params->eye_water_depth_m;
  const float3 ray = open_water_ray(params, source);
  float3 radiance;
  if (ray.y > 1e-6 && d0 / ray.y < k_water_open_deep) {
    const float t = d0 / ray.y;
    const SceneGeometry geo = geometry_of(params);
    const InstanceDesc instance = ((InstanceDesc*)params->instances)[water_eye_instance(params)];
    const float3 position = params->camera.xyz + ray * t;
    const float2 local = (position - instance_from_eye(instance, params->eye)).xz;
    ResolveMaterial* materials = (ResolveMaterial*)geo.materials;
    const uint index = instance.material_base;
    const ResolveMaterial material = materials[index];
    const WaterParams w = water_of(material);
    float depth = k_water_open_deep;
    if ((material.flags & k_material_water_depth_map) != 0) {
      bool in_map = false;
      depth = water_open_depth(water_depth_map_of(materials[index + 1]), local, k_water_open_deep,
                               in_map);
    }
    // The pixel's angle over the ray's slant: the footprint on the level, as the refracted hit's
    // (water_refract.slang).
    const float p11 = length(params->view_proj[1].xyz);
    const float footprint = 2.0 / max(p11 * float(params->height), 1e-6) * t / ray.y;
    float dropped = 0.0;
    float3 n = water_normal_of(w, material.flags, geo.materials, index, local, params->water_time_s,
                               footprint, depth, dropped);
    n = water_micro_normal(n, local, params->water_time_s, footprint, dropped, w.direction);
    radiance = water_eye_ceiling(params, ray, n, t);
  } else {
    const WaterEyeMedium m = water_eye_medium(params, params->camera.xyz + float3(0.0, d0, 0.0));
    radiance = water_eye_scatter(m, d0, max(-ray.y, 0.0), k_water_open_deep);
  }
  float knee = 1.0;
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    radiance *= sky_exposure((SkyFrame*)sky->frame);
    knee = sky->shoulder;
  }
  return float4(display_output(radiance, knee, noise_pixel, display_target(params)), 1.0);
}

// Whether a surface under the level is the ground, by what it is: `water_refract_is_ground`'s rule
// (W369), which only the traced modules hold.
bool water_eye_is_ground(ResolveParams* params, uint material_flags, InstanceDesc instance) {
  return instance.terrain != 0u || (instance.flags & k_instance_uv_from_corner) != 0u ||
         (material_flags & k_water_wet_materials) != 0u ||
         (params->water_ground_mesh != 0u && instance.mesh + 1u == params->water_ground_mesh);
}

// **A surface under the level** (`surface`, its decoded material; `emissive`, its own light) lit by
// what the water lets down to it and seen over the eye's path in it. The ground is the volume
// tier's bed, `wet_bed`: its colour wetted whole and without its film's top (wet_ground.slang),
// which fs_resolve made by handing the ground's material a whole wetness wherever this function
// will draw it, whatever the shore's records said there. Any other surface is the refracted hit's
// model. One sun query, asked where the refracted beam leaves
// the surface, in place of the pixel's own; over the last `k_water_calm_depth` of depth its origin
// runs back to the pixel, since at the waterline that point is inside the bank.
//
// Not here: the lamps (their light would cross the water between), foliage's far side, a pane's
// far side, a smooth surface's traced reflection, and the material's occlusion, as in the refracted
// hit's model.
float3 water_eye_surface(ResolveParams* params, InstanceDesc instance, uint material_flags,
                         BrdfSurface surface, float3 emissive, float3 wet_bed, Surface s,
                         float3 from_eye, float ray_bias) {
  const float d0 = params->eye_water_depth_m;
  const float depth = max(d0 - from_eye.y, 0.0);
  const float3 top = float3(s.position.x, params->camera.y + d0, s.position.z);
  const WaterEyeMedium m = water_eye_medium(params, top);
  const float n_dot_l = dot(surface.normal, m.l);
  float3 beam = float3(0.0);
  if (n_dot_l > 0.0 && any(m.sun_in > float3(0.0))) {
    const float share = saturate(depth / k_water_calm_depth);
    const float3 leaves = s.position + m.l * (share * depth / m.cos_l);
    const float visible =
        shadow_visibility(params, k_shadow_sun, 0u, leaves,
                          share < 1.0 ? s.geometric : float3(0.0, 1.0, 0.0), ray_bias,
                          params->sun.xyz, 1e30);
    beam = m.sun_in * exp(-m.down * (depth / m.cos_l)) * visible;
  }
  const float3 sky = m.sky_in * exp(-m.down * (depth * k_water_diffuse_path));
  float3 light;
  if (water_eye_is_ground(params, material_flags, instance)) {
    light = emissive + wet_bed * (beam * (max(n_dot_l, 0.0) / k_brdf_pi) + sky);
  } else {
    light = emissive;
    if (n_dot_l > 0.0) light += brdf_direct(surface, m.l, beam);
    const float n_dot_v = max(dot(surface.normal, surface.view), 0.0);
    light += sky * (0.5 + 0.5 * surface.normal.y) *
             (brdf_env_albedo(surface, n_dot_v) * (1.0 - surface.metallic) +
              brdf_env_specular_of(surface, n_dot_v));
  }
  const float t = length(from_eye);
  const float mu = t > 0.0 ? -from_eye.y / t : 0.0;
  return water_eye_path(m, light * m.transmission, d0, mu, t);
}

#endif

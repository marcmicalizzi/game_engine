// **The water reflects what the picture holds, where no ray can be traced** (roadmap R462;
// `renderer.water.march_steps`, off; docs/subsystems/water.md, "Reflections without rays"). The
// view reflected off the wave's normal is marched through this view's own visibility buffer
// (depth_march.slang), and the surface of the pixel it meets is shaded anew towards the water by
// the function a traced reflection's hit is shaded by (`shade_hit`, hit_shade.slang), then seen
// through the air between. Where the march meets nothing, or is not to be believed, the sky stands as it
// did, and between the two the answer is their mix by the belief, so nothing ends in a line.
//
// **Why the met pixel is shaded and not read.** The resolve is one draw that writes each pixel's
// colour encoded and dithered for the display: while the water shades there is no lit colour of the
// far shore to read, neither this frame's nor in linear light. The visibility buffer is whole
// before the draw begins, and an id in it is all `shade_hit` needs. So there is no pass, no buffer
// and no frame of history, and what the water shows is lit towards the water and not towards the
// eye. Its price is that surface's shading a second time.
//
// It reads the depth and the id of the pixels it walks and nothing else of the frame's: never the
// visible list's order, which reaches it only as the place of a deformed instance's pool block.
//
// Included by visibility_resolve.slang with RESOLVE_WATER_MARCH alone, which the four modules
// visibility_resolve_water*_march.slang define over the untraced water module of their name. They
// are drawn with only while the switch is on; no other module reaches this file, so each of them,
// the untraced water modules included, is the bytes it was.

#include "depth_march.slang"
#include "hit_shade.slang"

// The walk's two quantities: the steps in the low byte and the thickness in centimetres above it
// (gfx::pack_water_march). It chooses nothing: the module does. Every pipeline of these modules is
// given it; the 0 a pipeline without it would read is no steps, and the sky.
[vk::constant_id(462)] const uint k_water_march = 0u;  // gfx::k_spec_water_march

// The march's reach, metres: the traced reflection's (gfx::k_water_reflect_m).
static const float k_water_march_m = 4000.0;

// The water's reflection along `r` from the surface `s`, or `sky` where the march has no answer.
float3 water_march_reflection(ResolveParams* params, Surface s, float3 r, float ray_bias,
                              float3 sky) {
  if (!(r.y > 1.0e-4)) return sky;
  const float3 origin = s.position + float3(0.0, ray_bias, 0.0);
  DepthMarchHit met;
  if (!depth_march(params->visibility, params->width, params->height, params->view_proj,
                   params->camera.xyz, origin, r, k_water_march_m, k_water_march & 255u,
                   float(k_water_march >> 8u) * 0.01, met)) {
    return sky;
  }
  uint64_t* visibility = (uint64_t*)params->visibility;
  const uint id = uint(visibility[met.pixel.y * params->width + met.pixel.x] & 0xffffffffu);
  uint visible_index;
  const uint2 entry = screen_hit_entry(params, id >> 8, visible_index);
  const SceneGeometry geo = geometry_of(params);
  const InstanceDesc instance = ((InstanceDesc*)params->instances)[entry.x];
  const TriangleFetch tri = fetch_triangle(geo, instance, visible_index, entry.y, id & 0xffu);
  const ScreenBarycentrics at =
      screen_barycentrics(tri, float2(met.pixel) + 0.5, params->view_proj, params->camera.xyz,
                          params->width, params->height);
  const float3 point = at.b.x * tri.p[0] + at.b.y * tri.p[1] + at.b.z * tri.p[2];
  // The met surface's plane, turned to the eye: the side the picture holds.
  float3 plane = cross(tri.p[1] - tri.p[0], tri.p[2] - tri.p[0]);
  plane /= max(length(plane), 1e-20);
  if (dot(plane, params->camera.xyz - point) < 0.0) plane = -plane;
  // The pixel's angle as water_reflection takes it, over the eye's own distance to the met pixel
  // for the facing, and over the mirrored path for the hit's texture level.
  const float angle =
      2.0 / max(length(params->view_proj[1].xyz) * float(params->height), 1e-6);
  const float belief =
      met.belief * depth_march_facing(plane, r, met.reach_m,
                                      angle * length(point - params->camera.xyz));
  if (!(belief > 0.0)) return sky;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = r;
  ray.TMin = 0.0;
  ray.TMax = k_water_march_m;
  SceneHit hit;
  hit.instance_id = entry.x;
  hit.geometry = id >> 8;  // the pixel's pair, as the modules that trace nothing decode it
  hit.primitive = id & 0xffu;
  hit.bary = at.b.yz;
  hit.t = length(point - origin);
  hit.far = false;
  hit.far_shadow = false;
  const float footprint_m = angle * (length(s.position - params->camera.xyz) + hit.t);
  float3 radiance = shade_hit(params, ray, hit, footprint_m, true, 0u);
  // The air between the surface and what it reflects, as `water_reflection` takes it.
  if (params->sky_params != 0) {
    float3 inscatter = float3(0.0);
    float transmittance = 1.0;
    sky_aerial((SkyParams*)params->sky_params, r, hit.t, inscatter, transmittance);
    radiance = radiance * transmittance + inscatter;
  }
  return lerp(sky, radiance, belief);
}

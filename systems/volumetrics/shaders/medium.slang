// The participating medium's mid tier (docs/subsystems/volumetrics.md; plan 04 §4.2, the
// 2026-09-24 direction note): view-aligned froxels filled from the medium's sources, integrated
// front to back, and applied to the frame's linear colour image (the renderer's frame pass,
// systems/renderer/frame_pass.h). Single scattering, the sun shadowed by the cascaded maps and lit
// through the air, the sky's ambient, one constant term for the light scattered more than once.
//
// **No absolute world position.** Every position here is in the frame's space, metres from the
// eye (ADR-0053); what is anchored to the world — the dust's ground, the plumes' brinks, the
// clouds' noise — arrives as an offset the CPU computed in f64 (`MediumParams`).
//
// **No history.** Every value is a function of this frame's block: the same frame is the same
// bytes (volumetrics_gpu_tests.cpp).

#include "../../../domain/gfx/shaders/sky.slang"
#include "../../../domain/gfx/shaders/view_ray.slang"

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];
[[vk::binding(1, 0)]] RWTexture2D<float4> g_storage_images[];
[[vk::binding(2, 0)]] SamplerState g_samplers[];

static const float k_pi = 3.14159265358979323846;

// Mirrors gfx::ShadowCascade (80 bytes) and gfx::ShadowMapParams (400 bytes), as the resolve has
// them (visibility_resolve.slang), which this file may not include: it declares the resolve's own
// push constant and entry points.
struct MediumCascade {
  column_major float4x4 view_proj;
  float texel_world;
  float depth_range;
  float bias;
  float pad;
};
struct MediumShadowMaps {
  MediumCascade cascades[4];
  float4 light_right;
  float4 light_up;
  float4 light_dir;
  uint cascade_count;
  uint resolution;
  uint texture;
  uint sampler;
  float max_slope;
  uint tiles;
  float normal_offset;
  uint light;
};

// Mirrors volumetrics::PlumeSegment (48 bytes): one segment of a crest's brink and its plume.
struct PlumeSegment {
  float4 a;       // xyz the segment's first end (frame space), w the plume's peak extinction /m
  float4 b;       // xyz its second end, w the decay length downwind, m
  float4 shape;   // xy downwind (unit, horizontal), z the spread at the brink, w spread per metre
};

// Mirrors volumetrics::MediumParams (512 bytes): one view's block, per frame slot.
struct MediumParams {
  column_major float4x4 clip_to_eye;  // the view's clip space (reversed-Z depth) to the eye's frame
  column_major float4x4 clip_to_ray;  // the view's pixel to its ray direction (view_ray.slang)
  uint4 grid;          // froxels x, y, z, and the sources (k_source_*)
  float4 slices;       // near, far, ln(far / near), z / ln(far / near)
  float4 sun;          // xyz towards the sun, w the cascaded maps' depth bias in texels
  float4 sun_light;    // rgb the sun's light (outside the air with a sky), w 1 with a sky
  float4 ambient;      // rgb the stand-in's ambient radiance, w the exposure without a sky
  float4 dust;         // x extinction at the ground /m, y scale height m, z the ground's y, w eye alt
  float4 dust_albedo;  // rgb single-scattering albedo, w the phase's g
  float4 terms;        // x the constant multiple-scattering share, y the plumes' g, z, w unused
  uint4 rect;          // the view's rectangle of the colour image
  uint4 source;        // x, y its region of the visibility buffer, z the colour's storage slot, w 0
  float4 plume_grid;   // xy the grid's corner (frame space x, z), z its cell, w cells a side
  float4 cloud;        // x base m, y top m, z coverage, w type
  float4 cloud_origin; // xyz the noise's coordinate at the eye (wrapped, m), w the field's density
  float4 cloud_size;   // xy the march's texels, zw the full view's size it was marched for
  float4 cloud_shadow; // xy the map's corner (frame x, z), z its texel, w texels a side
  uint64_t visibility;    // this view's region of the visibility buffer
  uint64_t froxels;       // uint2[x * y * z]: four halves a cell
  uint64_t sky;           // SkyParams*, 0 for the stand-in
  uint64_t shadow_maps;   // MediumShadowMaps*, 0 without the cascaded maps
  uint64_t plumes;        // PlumeSegment[]
  uint64_t plume_cells;   // uint[cells^2 + 1] offsets into plume_index, then the indices
  uint64_t clouds;        // uint2[cloud texels]: the march's four halves a texel
  uint64_t cloud_shadow_map;  // float[texels^2]: the clouds' transmittance towards the sun
  uint64_t fires;         // MediumFire[fire_count] (R85)
  uint fire_count;
  uint fire_near;         // how many of them the apply marches as a near flame
  float4 fire_terms;      // x the smoke's albedo, y the near flames' steps, z the per-pixel fire light's samples, w its reach in slice depths
  uint64_t fire_scatter;  // uint2[x * y * z]: this view's scatter x transmittance grid, 0 without near fires (R117)
#ifdef MEDIUM_FOG
  uint64_t fog;           // MediumFog* (R466), 0 for a scene that asks for none
  uint pad[8];
#else
  uint pad[10];
#endif
};

#ifdef MEDIUM_SUN_VOLUME  // medium_shafts.slang: the fill beside the sun's traced visibility (R465)
#include "sun_volume.slang"
#endif

struct MediumPush {
  uint64_t params;
#ifdef MEDIUM_SUN_VOLUME
  uint64_t volume;  // SunVolumeParams*
#endif
};
[[vk::push_constant]] ConstantBuffer<MediumPush> g_push;

static const uint k_source_dust = 1u;
static const uint k_source_plumes = 2u;
static const uint k_source_clouds = 4u;
static const uint k_source_shadows = 8u;  // the cascaded maps are drawn this frame
static const uint k_source_fire = 16u;    // the fires' flames, light and smoke (R85)

// ---- the scattering model ----------------------------------------------------------------------

// Henyey-Greenstein: the share of light scattered through the angle whose cosine is `mu`, between
// the direction the light travels and the one it leaves in, per steradian.
float hg_phase(float mu, float g) {
  const float g2 = g * g;
  return (1.0 - g2) / (4.0 * k_pi * pow(max(1.0 + g2 - 2.0 * g * mu, 1.0e-4), 1.5));
}

// Four halves in two words. **What is packed is exposed light** (and a transmittance or an
// extinction), never raw radiance in sun units: a full moon's cloud is about 1e-7 of a sun unit,
// a few of a half's denormal steps of 6e-8, which the exposure then scaled into colour bands, a
// different staircase per channel (volumetrics.md, "The march"). Exposed, the light sits where a
// display wants it, 0 to a few hundred, with a half's ten bits of mantissa at every level. The
// clamp to the largest finite half and the NaN to 0 are a guard, not a tone curve: a value past
// 65,504 would be infinity, and a channel that is infinity or NaN beside two finite ones is a
// flat saturated region of one hue.
static const float k_half_max = 65504.0;
float half_guard(float x) { return isnan(x) ? 0.0 : clamp(x, -k_half_max, k_half_max); }
uint2 pack_halves(float4 v) {
  const float4 g = float4(half_guard(v.x), half_guard(v.y), half_guard(v.z), half_guard(v.w));
  return uint2(f32tof16(g.x) | (f32tof16(g.y) << 16), f32tof16(g.z) | (f32tof16(g.w) << 16));
}
float4 unpack_halves(uint2 p) {
  return float4(f16tof32(p.x & 0xffffu), f16tof32(p.x >> 16), f16tof32(p.y & 0xffffu),
                f16tof32(p.y >> 16));
}

// The distance to slice boundary `k` (exponential slices from `near` to `far`).
float slice_distance(MediumParams* p, float k) {
  return p->slices.x * exp(k / float(p->grid.z) * p->slices.z);
}

// ---- the dust haze ------------------------------------------------------------------------------

// Extinction at a point of the frame's space: the ground's density falling off with the height
// above the dust's ground (`dust.z`, the ground under the eye), never more than at the ground.
float dust_extinction(MediumParams* p, float3 x) {
  const float h = max(x.y - p->dust.z, 0.0);
  return p->dust.x * exp(-h / p->dust.y);
}

// The dust's optical depth along the eye's ray `dir` between distances a and b, in closed form:
// the exponential above the ground, and the ground's density below it (volumetrics.h,
// `dust_optical_depth`, is the same arithmetic on the CPU).
float dust_optical_depth(MediumParams* p, float dy, float a, float b) {
  if (b <= a) return 0.0;
  const float sigma0 = p->dust.x;
  const float H = p->dust.y;
  const float g = p->dust.z;  // the ground's y in the frame: h(t) = t dy - g
  // Where the ray crosses the ground's height, if it does going down.
  float t0 = 3.0e38;
  if (dy < 0.0) t0 = max(g / dy, 0.0);
  float tau = 0.0;
  const float e_hi = min(b, t0);
  if (e_hi > a) {
    if (abs(dy) < 1.0e-5) {
      tau += sigma0 * exp(min(g / H, 0.0)) * (e_hi - a);
    } else {
      // integral of sigma0 exp(-(t dy - g) / H) dt
      const float k = dy / H;
      tau += sigma0 * exp(g / H) * (exp(-a * k) - exp(-e_hi * k)) / k;
    }
  }
  if (b > t0) tau += sigma0 * (b - max(a, t0));
  return tau;
}

// ---- the crest plumes (W45) ---------------------------------------------------------------------

// volumetrics.cpp's `plume_density`, the same arithmetic: where the point is in the ribbon, x - a =
// u (b - a) + t w over the ground; nothing upwind of the brink; a half-Gaussian about a centre that
// rises downwind, wider above than below, falling off past the brink's ends, spread and decaying.
static const float k_plume_lift = 0.04;
static const float k_plume_floor = 0.35;
float plume_density(PlumeSegment s, float3 x) {
  const float ex = s.b.x - s.a.x;
  const float ez = s.b.z - s.a.z;
  const float dx = x.x - s.a.x;
  const float dz = x.z - s.a.z;
  const float wx = s.shape.x;
  const float wz = s.shape.y;
  const float det = ex * wz - ez * wx;
  const float len = sqrt(ex * ex + ez * ez);
  if (abs(det) < 1.0e-3 * len || len <= 0.0) return 0.0;
  const float u = (dx * wz - dz * wx) / det;
  const float t = (ex * dz - ez * dx) / det;
  if (t < 0.0) return 0.0;
  const float sigma = s.shape.z + s.shape.w * t;
  const float over = (u < 0.0 ? -u : (u > 1.0 ? u - 1.0 : 0.0)) * len;
  const float lateral = exp(-0.5 * (over / sigma) * (over / sigma));
  const float uc = clamp(u, 0.0, 1.0);
  const float centre = s.a.y + (s.b.y - s.a.y) * uc + k_plume_lift * t;
  const float dy = x.y - centre;
  const float spread = dy >= 0.0 ? sigma : sigma * k_plume_floor;
  const float vertical = exp(-0.5 * (dy / spread) * (dy / spread));
  return s.a.w * (s.shape.z / sigma) * exp(-t / s.b.w) * lateral * vertical;
}

// Every plume over the point's cell of the binning grid.
float plumes_at(MediumParams* p, float3 x) {
  if ((p->grid.w & k_source_plumes) == 0 || p->plumes == 0) return 0.0;
  const float n = p->plume_grid.w;
  const float2 c = (x.xz - p->plume_grid.xy) / p->plume_grid.z;
  if (c.x < 0.0 || c.y < 0.0 || c.x >= n || c.y >= n) return 0.0;
  const uint index = uint(c.y) * uint(n) + uint(c.x);
  uint* cells = (uint*)p->plume_cells;
  PlumeSegment* segments = (PlumeSegment*)p->plumes;
  const uint end = cells[index + 1];
  float sum = 0.0;
  for (uint i = cells[index]; i < end; ++i) sum += plume_density(segments[cells[i]], x);
  return sum;
}

// ---- light at a point --------------------------------------------------------------------------

// The sun's visibility through the cascaded maps at a froxel: one gather of the 2 x 2 texels round
// the point in the first cascade that holds it, each compared against the point's own depth plus
// a bias of `sun.w` texels; 1 outside every cascade.
float medium_cascade(MediumParams* p, float3 x) {
  if ((p->grid.w & k_source_shadows) == 0 || p->shadow_maps == 0) return 1.0;
  MediumShadowMaps* maps = (MediumShadowMaps*)p->shadow_maps;
  const float res = float(maps->resolution);
  const float2 atlas = float2(res * float(maps->tiles), res);
  for (uint c = 0; c < maps->cascade_count; ++c) {
    const MediumCascade cascade = maps->cascades[c];
    const float4 clip = mul(cascade.view_proj, float4(x, 1.0));
    if (clip.z < 0.0 || clip.z > 1.0) continue;
    const float2 t = float2((clip.x * 0.5 + 0.5) * res, (0.5 - clip.y * 0.5) * res);
    if (t.x < 1.0 || t.y < 1.0 || t.x > res - 1.0 || t.y > res - 1.0) continue;
    const float2 at = float2(float(c) * res + t.x, t.y) / atlas;
    const float4 g = g_textures[maps->texture].Gather(g_samplers[maps->sampler], at);
    const float z = clip.z + p->sun.w * cascade.texel_world / cascade.depth_range;
    // Reversed depth towards the light: a texel holding more than the point is between it and the
    // sun.
    const float4 lit = float4(z >= g.x ? 1.0 : 0.0, z >= g.y ? 1.0 : 0.0, z >= g.z ? 1.0 : 0.0,
                              z >= g.w ? 1.0 : 0.0);
    return dot(lit, float4(0.25, 0.25, 0.25, 0.25));
  }
  return 1.0;
}

// The sun's light arriving at a point, unshadowed: through the air above it with a sky, the
// stand-in's white intensity without one.
float3 sun_at(MediumParams* p, float3 x) {
  if (p->sun_light.w == 0.0) return p->sun_light.rgb;
  SkyParams* sky = (SkyParams*)p->sky;
  return sky_light_at(sky, float3(0.0, p->dust.w + x.y, 0.0), p->sun.xyz, p->sun_light.rgb);
}

// The light a medium scatters isotropically from the whole sky: the mean of the two hemispheres'
// ambient radiance, or the stand-in's.
float3 ambient_at(MediumParams* p) {
  if (p->sun_light.w == 0.0) return p->ambient.rgb;
  SkyParams* sky = (SkyParams*)p->sky;
  SkyFrame* frame = (SkyFrame*)sky->frame;
  return 0.5 * (sky_ambient(frame, float3(0.0, 1.0, 0.0)) + sky_ambient(frame, float3(0.0, -1.0, 0.0)));
}

float frame_exposure(MediumParams* p) {
  if (p->sun_light.w == 0.0) return p->ambient.w;
  SkyParams* sky = (SkyParams*)p->sky;
  return sky_exposure((SkyFrame*)sky->frame);
}

// What a unit of scattering coefficient at a point sends towards the eye along `dir`, per metre:
// the sun through the phase function, shadowed, plus the constant share of the sun scattered more
// than once (which reaches the shadow too), plus the sky's ambient.
float3 source_light(MediumParams* p, float3 x, float3 dir, float g, float shadow) {
  const float3 sun = sun_at(p, x);
  const float mu = dot(p->sun.xyz, dir);
  return sun * (hg_phase(mu, g) * shadow + p->terms.x / (4.0 * k_pi)) + ambient_at(p);
}

// ---- the far-field clouds (R83) ----------------------------------------------------------------
//
// volumetrics.cpp's `cloud_density` and its noises, the same arithmetic: value-noise fbm in
// Perlin's role, remapped by inverted Worley cells, a height profile by the type, the coverage's
// threshold, a finer Worley erosion. Lattices wrap at the field's period on x and z, so the noise
// coordinate the CPU reduced (`cloud_origin`) is seamless.

static const float k_cloud_period = 131072.0;
static const float k_cloud_shape = 4096.0;
static const float k_cloud_cell = 2048.0;
static const float k_cloud_detail = 512.0;
static const uint k_cloud_steps = 48;
static const float k_cloud_phase_forward = 0.8;
static const float k_cloud_phase_back = -0.3;
static const float k_cloud_phase_mix = 0.7;
static const float k_cloud_multiple = 0.3;
static const float k_cloud_far = 60000.0;  // the march stops this far along a grazing ray

uint cloud_hash(int x, int y, int z, uint seed) {
  uint h = seed * 0x9E3779B9u ^ uint(x) * 0x85EBCA6Bu ^ uint(y) * 0xC2B2AE35u ^ uint(z) * 0x27D4EB2Fu;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return h;
}
int cloud_wrap(int v, int period) {
  const int m = v % period;
  return m < 0 ? m + period : m;
}
float cloud_unit(uint h) { return float(h >> 8) * (1.0 / 16777216.0); }
float value_noise(float3 q, int period, uint seed) {
  const float3 f = floor(q);
  const int3 i = int3(f);
  float3 t = q - f;
  t = t * t * (3.0 - 2.0 * t);
  float c[8];
  for (uint k = 0; k < 8; ++k) {
    c[k] = cloud_unit(cloud_hash(cloud_wrap(i.x + int(k & 1), period), i.y + int((k >> 1) & 1),
                                 cloud_wrap(i.z + int(k >> 2), period), seed));
  }
  const float x00 = c[0] + (c[1] - c[0]) * t.x, x10 = c[2] + (c[3] - c[2]) * t.x;
  const float x01 = c[4] + (c[5] - c[4]) * t.x, x11 = c[6] + (c[7] - c[6]) * t.x;
  const float y0 = x00 + (x10 - x00) * t.y, y1 = x01 + (x11 - x01) * t.y;
  return y0 + (y1 - y0) * t.z;
}
float worley(float3 q, int period, uint seed) {
  const float3 f = floor(q);
  const int3 i = int3(f);
  float best = 9.0;
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const uint h = cloud_hash(cloud_wrap(i.x + dx, period), i.y + dy, cloud_wrap(i.z + dz, period),
                                  seed ^ 0x5bd1e995u);
        const float3 d = float3(float(dx) + cloud_unit(h), float(dy) + cloud_unit(h * 0x27d4eb2du),
                                float(dz) + cloud_unit(h * 0x165667b1u)) -
                         (q - f);
        best = min(best, dot(d, d));
      }
    }
  }
  return 1.0 - min(sqrt(best), 1.0);
}

// The layer's extinction at noise coordinate (q.x, q.z) and altitude q.y. `detail` off is the
// coarse shape alone, which the light's march towards the sun reads.
float cloud_density(MediumParams* p, float3 q, bool detail) {
  const float base = p->cloud.x;
  const float top = p->cloud.y;
  const float coverage = p->cloud.z;
  const float h = (q.y - base) / (top - base);
  if (h <= 0.0 || h >= 1.0 || coverage <= 0.0) return 0.0;
  const uint seed = p->source.w;
  const int shape_period = int(k_cloud_period / k_cloud_shape);
  const float3 s = q / k_cloud_shape;
  const float fbm = 0.625 * value_noise(s, shape_period, seed) +
                    0.25 * value_noise(2.0 * s, 2 * shape_period, seed + 1u) +
                    0.125 * value_noise(4.0 * s, 4 * shape_period, seed + 2u);
  const float w = worley(q / k_cloud_cell, int(k_cloud_period / k_cloud_cell), seed);
  const float pw = saturate((fbm - (w - 1.0)) / (2.0 - w));
  const float shape_top = 0.35 + 0.65 * p->cloud.w;
  const float profile = smoothstep(0.0, 0.08, h) * (1.0 - smoothstep(0.6 * shape_top, shape_top, h));
  float d = saturate((pw * profile - (1.0 - coverage)) / coverage);
  if (d <= 0.0) return 0.0;
  if (detail) {
    const float e = worley(q / k_cloud_detail, int(k_cloud_period / k_cloud_detail), seed + 7u);
    d = saturate((d - 0.3 * (1.0 - e)) / (1.0 - 0.3 * (1.0 - e)));
  }
  return d * p->cloud_origin.w;
}

// A point of the frame's space as the clouds' noise coordinate: its offset from the eye plus the
// eye's coordinate the CPU computed, and its altitude.
float3 cloud_coordinate(MediumParams* p, float3 x) {
  return float3(p->cloud_origin.x + x.x, p->dust.w + x.y, p->cloud_origin.z + x.z);
}

// Where a ray from the eye's altitude in direction `dir` is inside the slab: [t0, t1], or false.
bool cloud_slab(MediumParams* p, float3 dir, out float t0, out float t1) {
  const float a = p->dust.w;
  const float base = p->cloud.x;
  const float top = p->cloud.y;
  t0 = 0.0;
  t1 = 0.0;
  if (abs(dir.y) < 1.0e-4) {
    if (a <= base || a >= top) return false;
    t1 = k_cloud_far;
    return true;
  }
  const float tb = (base - a) / dir.y;
  const float tt = (top - a) / dir.y;
  t0 = max(min(tb, tt), 0.0);
  t1 = min(max(tb, tt), t0 + k_cloud_far);
  return t1 > t0;
}

// Interleaved gradient noise (Jimenez 2014): a per-pixel offset in [0, 1) whose neighbours in any
// 3 x 3 block cover the interval nearly evenly, so a filter as small as the upsample's averages the
// march's sampling error away where a white hash leaves salt — a fixed screen pattern that the
// clouds then drift through, the "static" (volumetrics.md, "The march"). No frame in it: the same
// frame is the same bytes.
float gradient_noise(float2 pixel) {
  return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float cloud_phase(float mu) {
  return lerp(hg_phase(mu, k_cloud_phase_back), hg_phase(mu, k_cloud_phase_forward), k_cloud_phase_mix);
}

// The clouds' transmittance towards the sun from a point on a horizontal plane of the frame's
// space (the dust's ground), through the slab's coarse shape in eight steps: the map the froxels
// read, `cloud_shadow` texels a side round the eye.
[shader("compute")]
[numthreads(8, 8, 1)]
void cloud_shadow_main(uint3 id : SV_DispatchThreadID) {
  MediumParams* p = (MediumParams*)g_push.params;
  const uint n = uint(p->cloud_shadow.w);
  if (id.x >= n || id.y >= n) return;
  float transmittance = 1.0;
  const float3 sun = p->sun.xyz;
  if (sun.y > 0.02) {
    const float3 g = float3(p->cloud_shadow.x + (float(id.x) + 0.5) * p->cloud_shadow.z, p->dust.z,
                            p->cloud_shadow.y + (float(id.y) + 0.5) * p->cloud_shadow.z);
    const float alt = p->dust.w + g.y;
    const float t0 = max((p->cloud.x - alt) / sun.y, 0.0);
    const float t1 = max((p->cloud.y - alt) / sun.y, t0);
    const float step = (t1 - t0) / 8.0;
    float tau = 0.0;
    for (uint i = 0; i < 8; ++i) {
      const float3 x = g + sun * (t0 + (float(i) + 0.5) * step);
      tau += cloud_density(p, cloud_coordinate(p, x), false) * step;
    }
    transmittance = exp(-tau);
  }
  ((float*)p->cloud_shadow_map)[id.y * n + id.x] = transmittance;
}

// The clouds' transmittance towards the sun at a froxel: where the sun's ray through it crosses the
// map's plane, bilinear.
float cloud_sun(MediumParams* p, float3 x) {
  if ((p->grid.w & k_source_clouds) == 0 || p->cloud_shadow_map == 0 || p->sun.y <= 0.02) return 1.0;
  const float3 sun = p->sun.xyz;
  const float2 at = x.xz - sun.xz * ((x.y - p->dust.z) / sun.y);
  const float n = p->cloud_shadow.w;
  const float2 c = clamp((at - p->cloud_shadow.xy) / p->cloud_shadow.z - 0.5, float2(0.0), float2(n - 1.0));
  const uint2 c0 = uint2(c);
  const uint2 c1 = min(c0 + 1, uint2(uint(n) - 1));
  const float2 f = c - float2(c0);
  float* map = (float*)p->cloud_shadow_map;
  const uint w = uint(n);
  const float a = lerp(map[c0.y * w + c0.x], map[c0.y * w + c1.x], f.x);
  const float b = lerp(map[c1.y * w + c0.x], map[c1.y * w + c1.x], f.x);
  return lerp(a, b, f.y);
}

// The march through the slab, at a quarter of the view's pixels a side: single scattering with the
// two-lobe phase, the sun through the air at the sample's altitude and through the cloud above it
// (four samples towards the sun), one octave of multiple scattering at a quarter of that depth,
// the sky's ambient; then the air between the eye and the cloud from the aerial table. Each texel
// marches along its own pixel's direction, whatever the full-resolution pixels under it hold, so no
// texel carries a surface's depth and the upsample needs no depth weights: the layer is composited
// into sky pixels only. The samples are offset by a hash of the texel — a fixed pattern, no frame in
// it.
[shader("compute")]
[numthreads(8, 8, 1)]
void cloud_march_main(uint3 id : SV_DispatchThreadID) {
  MediumParams* p = (MediumParams*)g_push.params;
  const uint cw = uint(p->cloud_size.x);
  const uint ch = uint(p->cloud_size.y);
  if (id.x >= cw || id.y >= ch) return;
  const float2 pixel = (float2(id.xy) + 0.5) * float(4.0);
  const float2 ndc = float2(pixel.x / p->cloud_size.z * 2.0 - 1.0, 1.0 - pixel.y / p->cloud_size.w * 2.0);
  const float3 dir = view_ray_direction(p->clip_to_ray, ndc);
  float3 light = float3(0.0);
  float transmittance = 1.0;
  float t0, t1;
  if (cloud_slab(p, dir, t0, t1)) {
    const float step = (t1 - t0) / float(k_cloud_steps);
    const float jitter = gradient_noise(float2(id.xy));
    const float mu = dot(p->sun.xyz, dir);
    const float phase = cloud_phase(mu);
    const float3 ambient = ambient_at(p);
    float weighted = 0.0;
    float weight = 0.0;
    for (uint i = 0; i < k_cloud_steps && transmittance > 0.003; ++i) {
      const float t = t0 + (float(i) + jitter) * step;
      const float3 x = dir * t;
      const float3 q = cloud_coordinate(p, x);
      const float s = cloud_density(p, q, true);
      if (s <= 0.0) continue;
      float tau_sun = 0.0;
      if (p->sun.y > -0.1) {
        float d = 0.0;
        float l = 120.0;
        for (uint k = 0; k < 4; ++k) {
          const float3 xs = x + p->sun.xyz * (d + 0.5 * l);
          tau_sun += cloud_density(p, cloud_coordinate(p, xs), false) * l;
          d += l;
          l *= 2.0;
        }
      }
      const float3 sun = sun_at(p, x);
      const float3 source = s * (sun * (phase * exp(-tau_sun) +
                                        k_cloud_multiple * exp(-0.25 * tau_sun) / (4.0 * k_pi)) +
                                 ambient);
      const float slice_t = exp(-s * step);
      light += transmittance * source * (1.0 - slice_t) / s;
      weighted += transmittance * (1.0 - slice_t) * t;
      weight += transmittance * (1.0 - slice_t);
      transmittance *= slice_t;
    }
    // The air between the eye and the cloud, at the cloud's mean distance: what it takes out of the
    // cloud's light and what it scatters in where the cloud now hides the sky behind it.
    if (weight > 0.0 && p->sun_light.w != 0.0) {
      float3 inscatter;
      float air;
      sky_aerial((SkyParams*)p->sky, dir, weighted / weight, inscatter, air);
      light = light * air + inscatter * (1.0 - transmittance);
    }
  }
  // Stored exposed: the frame's exposure is the one the apply composites under (one per frame,
  // every view's), so the apply adds the texel as it is.
  ((uint2*)p->clouds)[id.y * cw + id.x] = pack_halves(float4(light * frame_exposure(p), transmittance));
}

// The cubic B-spline's four weights at fraction f: a smoothing kernel, not an interpolating one.
float4 bspline_weights(float f) {
  const float g = 1.0 - f;
  return float4(g * g * g, 4.0 - 6.0 * f * f + 3.0 * f * f * f, 4.0 - 6.0 * g * g + 3.0 * g * g * g,
                f * f * f) /
         6.0;
}

// The march's texels at a full-resolution pixel of the view: **a cubic B-spline over the 4 x 4
// texels round it**, which upsamples and filters in one — the march's per-texel sampling error
// (its offset and its 48 samples) averaged over its neighbours instead of drawn as 4 x 4-pixel
// salt, as a bilinear upsample drew it (R112). No depth weights: every texel is the sky's.
float4 clouds_at(MediumParams* p, uint2 pixel) {
  const int cw = int(p->cloud_size.x);
  const int ch = int(p->cloud_size.y);
  const float2 c = (float2(pixel) + 0.5) / 4.0 - 0.5;
  const float2 base = floor(c);
  const float2 f = c - base;
  const float4 wx = bspline_weights(f.x);
  const float4 wy = bspline_weights(f.y);
  uint2* t = (uint2*)p->clouds;
  float4 sum = float4(0.0);
  for (int j = 0; j < 4; ++j) {
    const int y = clamp(int(base.y) - 1 + j, 0, ch - 1);
    float4 row = float4(0.0);
    for (int i = 0; i < 4; ++i) {
      const int x = clamp(int(base.x) - 1 + i, 0, cw - 1);
      row += wx[i] * unpack_halves(t[y * cw + x]);
    }
    sum += wy[j] * row;
  }
  return sum;
}

#ifdef MEDIUM_FOG
// ---- water fog, and the ground under each froxel (R466) -----------------------------------------
//
// volumetrics.md, "Water fog". Compiled by medium_fog.slang and medium_fog_shafts.slang alone. A
// fog is a layer: its density whole up to a height over its reference and falling off by e every
// scale height above it. The reference is the terrain under the place, taken towards the low ground
// round it by a share, so a fog lies along the ground or fills a valley level. A dust that asks for
// it lies the same way.

static const uint k_source_fog = 32u;

// Mirrors volumetrics::MediumFog (128 bytes): the frame's, every view's.
struct MediumFog {
  float4 fog;       // x extinction in the layer /m, y scale height m, z the layer's depth m, w its pool share
  float4 light;     // x the droplets' albedo, y their phase's g, zw 0
  float4 noise;     // xyz the noise's coordinate at the eye, in its cells, w its strength
  float4 dust;      // x 1 when the dust lies on the ground under each place, y its pool share, z cells a metre, w 0
  float4 map;       // xy the ground map's first point (frame x, z), z its points a metre, w its base's y in the frame
  uint4 ids;        // x the map's points a side (0: no terrain), y the noise's period in cells, z its seed, w 0
  uint64_t ground;  // float2[side * side]: the ground and the low ground round it, metres over the base
  uint pad[6];
};

// The y, in the frame, a layer of pool share `pool` stands on at a place: volumetrics.cpp's
// `ground_reference`, bilinear between the map's points and held at its edge past it.
float fog_reference(MediumFog* f, float2 xz, float pool) {
  if (f->ids.x < 2) return f->map.w;
  const uint side = f->ids.x;
  const float2 c = clamp((xz - f->map.xy) * f->map.z, float2(0.0), float2(float(side - 1)));
  const uint2 c0 = uint2(c);
  const uint2 c1 = min(c0 + 1, uint2(side - 1));
  const float2 t = c - float2(c0);
  float2* ground = (float2*)f->ground;
  const float2 a = lerp(ground[c0.y * side + c0.x], ground[c0.y * side + c1.x], t.x);
  const float2 b = lerp(ground[c1.y * side + c0.x], ground[c1.y * side + c1.x], t.x);
  const float2 g = lerp(a, b, t.y);
  return f->map.w + lerp(g.x, g.y, pool);
}

// volumetrics.cpp's `layer_optical_depth`, the same arithmetic: a layer of extinction `sigma0` whose
// top is at the frame's y `top`, along the eye's ray of vertical component `dy` between distances a
// and b. Bounded whichever side of the top the eye is on, where `dust_optical_depth` takes the eye
// to be over its ground.
float layer_integral(float h, float H) { return h <= 0.0 ? h : H * (1.0 - exp(-h / H)); }
float layer_optical_depth(float sigma0, float H, float top, float dy, float a, float b) {
  if (b <= a || sigma0 <= 0.0) return 0.0;
  const float ha = a * dy - top;
  const float hb = b * dy - top;
  if (abs(hb - ha) < 0.01 * H) return sigma0 * exp(-max(0.5 * (ha + hb), 0.0) / H) * (b - a);
  return sigma0 * (layer_integral(hb, H) - layer_integral(ha, H)) / dy;
}

// The noise's factor on the fog's density at a point, 1 in the mean (volumetrics.cpp's
// `fog_factor`), fading out where the froxel is deeper than the noise's cell and would sample it
// once.
float fog_factor(MediumFog* f, float3 x, float depth) {
  if (f->noise.w <= 0.0) return 1.0;
  const float3 q = f->noise.xyz + x * f->dust.z;
  const int period = int(f->ids.y);
  const float n = 0.65 * value_noise(q, period, f->ids.z) +
                  0.35 * value_noise(2.0 * q, 2 * period, f->ids.z + 1u);
  const float strength = f->noise.w * saturate(1.5 - depth * f->dust.z);
  return 1.0 + strength * (2.0 * n - 1.0);
}

// volumetrics.cpp's `fog_phase`: the droplets' lobe with the share `spread` of it sent evenly every
// way. It integrates to 1 over the sphere whatever the share.
float fog_phase(float mu, float g, float spread) {
  return lerp(hg_phase(mu, g), 1.0 / (4.0 * k_pi), spread);
}

// What a unit of the fog's scattering coefficient sends towards the eye, per metre. The sun that
// reaches the point, dimmed by the fog above it and by the shadow, sent out by `fog_phase`: the
// constant share scattered more than once is taken out of that light and not added to it, as
// `source_light` adds it, so no more leaves than the beam lost. And the sky's ambient. `top` the
// layer's y.
float3 fog_light(MediumParams* p, MediumFog* f, float3 x, float3 dir, float top, float shadow) {
  const float over = x.y - top;
  const float H = f->fog.y;
  const float above = over <= 0.0 ? H - over : H * exp(-over / H);
  const float tau = f->fog.x * above / max(p->sun.y, 0.02);
  const float mu = dot(p->sun.xyz, dir);
  return f->light.x *
         (sun_at(p, x) * (fog_phase(mu, f->light.y, p->terms.x) * shadow * exp(-tau)) +
          ambient_at(p));
}

// The dust in a froxel between t0 and t1 along `dir`: the frame's one ground as it was, or the mean
// over the cell with the ground under the cell's centre.
float dust_in_cell(MediumParams* p, float3 x, float3 dir, float t0, float t1) {
  MediumFog* f = (MediumFog*)p->fog;
  if (f->dust.x == 0.0) return dust_extinction(p, x);
  const float top = fog_reference(f, x.xz, f->dust.y);
  return layer_optical_depth(p->dust.x, p->dust.y, top, dir.y, t0, t1) / (t1 - t0);
}

// Both media past the froxels, in closed form over the ground under the point where the ray leaves
// them: the light they send, not yet exposed, and their transmittance. No noise and no shadow, and
// one height of ground for the rest of the ray (volumetrics.md, "Water fog", its limits).
float4 fog_tail(MediumParams* p, float3 dir, float from, float to) {
  MediumFog* f = (MediumFog*)p->fog;
  const float3 at = dir * from;
  float tau_dust = 0.0;
  float tau_fog = 0.0;
  float3 light = float3(0.0);
  if ((p->grid.w & k_source_dust) != 0) {
    tau_dust = f->dust.x == 0.0
                   ? dust_optical_depth(p, dir.y, from, to)
                   : layer_optical_depth(p->dust.x, p->dust.y, fog_reference(f, at.xz, f->dust.y),
                                         dir.y, from, to);
    tau_dust = min(tau_dust, 80.0);
    light += tau_dust * p->dust_albedo.rgb * source_light(p, at, dir, p->dust_albedo.w, 1.0);
  }
  if ((p->grid.w & k_source_fog) != 0) {
    const float top = fog_reference(f, at.xz, f->fog.w) + f->fog.z;
    tau_fog = min(layer_optical_depth(f->fog.x, f->fog.y, top, dir.y, from, to), 80.0);
    light += tau_fog * fog_light(p, f, at, dir, top, 1.0);
  }
  const float tau = tau_dust + tau_fog;
  if (tau <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  const float transmittance = exp(-tau);
  return float4(light / tau * (1.0 - transmittance), transmittance);
}
#endif

// ---- fire (R85) --------------------------------------------------------------------------------
//
// volumetrics.md, "Fire" (R113 reworks the flame's top). Each fire of the frame (renderer::FrameFire, its light already in the
// resolve's array) is three things here: **a flame**, an emissive, weakly absorbing volume of
// seeded noise rising over the base radius and height at the puffing's cadence — marched per pixel
// in the apply while it is wider than about two froxel columns (`k_fire_march_widths`), a smooth
// blob of the same light in the froxels past that, blended across a band; **its light scattered** by the dust, the plumes and the smoke round
// it (inverse square windowed as the resolve's, the dust's phase, no shadow); and **smoke**, a
// column leaving the flame's top that rises, bends with the wind and spreads, at a darker albedo.
// Everything is a function of the fire's seed and the frame's clock: the CPU hands the noise's
// offsets already reduced to their periods (`medium_fire`, volumetrics.cpp).

// Mirrors volumetrics::MediumFire (128 bytes).
struct MediumFire {
  float4 base;      // xyz the flame's base (frame space), w its radius
  float4 flame;     // x its height, y absorption /m, z the noise's rise (cells, mod the period), w cell
  float4 emission;  // rgb the flame's emission /m at density 1 (raw, not exposed), w the march's share
  float4 light;     // xyz the light (frame space), w its reach
  float4 light_rgb; // rgb its colour times its intensity at this clock (raw), w the flame's top, of its height
  float4 smoke;     // x extinction /m at the top, y rise m/s, z spread per metre, w fade length m
  float4 wind;      // xz the wind at the fire (m/s), y the smoke's start radius, w the noise's cell up
  uint4 ids;        // x the seed, y 1 when the apply marches this flame, zw 0
};

static const float k_fire_noise_period = 64.0;  // the noise's lattice wraps on y, in cells
static const float k_flame_reach = 1.6;         // the flame's bounds, of its radius across
// The field's envelope reaches zero here, of the flame's height (R113). Above it the noise's term
// has the same amplitude at every height, so the field has no top of its own: it is windowed to
// nothing between here and the flame's top, `MediumFire::light_rgb.w` (volumetrics.h `flame_top`:
// the end of McCaffrey's intermittent region, 1.5 of the height for the campfire), where the
// bounds end too.
static const float k_flame_envelope_end = 1.12;

// Value noise whose lattice wraps at `period` cells on y only: the flame's rise is an offset the
// CPU reduced to the period, so the noise is seamless at any clock.
float fire_noise(float3 q, int period, uint seed) {
  const float3 f = floor(q);
  const int3 i = int3(f);
  float3 t = q - f;
  t = t * t * (3.0 - 2.0 * t);
  float c[8];
  for (uint k = 0; k < 8; ++k) {
    c[k] = cloud_unit(cloud_hash(i.x + int(k & 1), cloud_wrap(i.y + int((k >> 1) & 1), period),
                                 i.z + int(k >> 2), seed));
  }
  const float x00 = c[0] + (c[1] - c[0]) * t.x, x10 = c[2] + (c[3] - c[2]) * t.x;
  const float x01 = c[4] + (c[5] - c[4]) * t.x, x11 = c[6] + (c[7] - c[6]) * t.x;
  const float y0 = x00 + (x10 - x00) * t.y, y1 = x01 + (x11 - x01) * t.y;
  return y0 + (y1 - y0) * t.z;
}

// The flame's density at a point, [0, 1]: an envelope narrow at the very base, widest a fifth of
// the way up and tapering to the top, whose axis sways with height, carved by two octaves of noise
// rising through it — little at the base, tongues higher up — and windowed to nothing between the
// envelope's end and the flame's top, so a tongue the noise carries above the envelope fades out
// rather than ending at the bounds (R113).
float flame_density(MediumFire f, float3 x) {
  const float3 d = x - f.base.xyz;
  const float height = f.flame.x;
  const float h = d.y / height;
  const float top = f.light_rgb.w;
  if (h < -0.05 || h > top) return 0.0;
  const float radius = f.base.w;
  const float reach = k_flame_reach * radius;
  if (dot(d.xz, d.xz) > reach * reach) return 0.0;
  const float cell = f.flame.w;
  const int period = int(k_fire_noise_period);
  const float3 q = float3(d.x / cell, d.y / f.wind.w - f.flame.z, d.z / cell);
  const uint seed = f.ids.x;
  const float n = 0.65 * fire_noise(q, period, seed) + 0.35 * fire_noise(2.0 * q, 2 * period, seed + 1u);
  const float3 qs = q * 0.35;
  const float2 sway = (float2(fire_noise(qs, period, seed + 2u), fire_noise(qs, period, seed + 3u)) - 0.5) *
                      (1.1 * radius * saturate(h));
  const float r = length(d.xz - sway) / radius;
  const float envelope =
      (0.75 + 0.25 * smoothstep(0.0, 0.2, h)) * pow(saturate(k_flame_envelope_end - h), 0.8);
  const float shape = envelope - r + (n - 0.5) * (0.35 + 0.9 * saturate(h));
  return saturate(shape * 1.6) * smoothstep(-0.05, 0.03, h) *
         (1.0 - smoothstep(k_flame_envelope_end, top, h));
}

// The flame's emission at a point (raw): as the density's square, so the core outshines the
// tongues' edges, hotter at the base, and redder where it is thin and towards the tips — the
// cooler soot glows deeper.
float3 flame_emission(MediumFire f, float3 x, float density) {
  const float h = saturate((x.y - f.base.y) / f.flame.x);
  const float3 tint = lerp(float3(1.0, 0.5, 0.35), float3(1.0, 1.0, 1.0), density) *
                      lerp(float3(1.0, 1.0, 1.0), float3(1.0, 0.72, 0.45), h);
  return f.emission.rgb * (density * density * (1.3 - 0.6 * h)) * tint;
}

// The smoke's extinction at a point (volumetrics.cpp's `smoke_density`, the same arithmetic): a
// column from the flame's top whose centre at a rise `s` has drifted `wind s / rise` downwind,
// Gaussian across with a radius growing by `spread` a metre of its path, the column's density
// falling as that radius grows (what rose is conserved across it) and by e over `fade` metres of
// path, faded in over the flame's top.
float smoke_density(MediumFire f, float3 x) {
  if (f.smoke.x <= 0.0) return 0.0;
  const float3 top = f.base.xyz + float3(0.0, f.flame.x, 0.0);
  const float s = x.y - top.y;
  if (s < -0.5 * f.flame.x) return 0.0;
  const float rise = max(f.smoke.y, 0.05);
  const float rs = max(s, 0.0);
  const float2 slope = f.wind.xz / rise;
  const float2 centre = top.xz + slope * rs;
  const float path = rs * sqrt(1.0 + dot(slope, slope));
  const float r0 = f.wind.y;
  const float sigma = r0 + f.smoke.z * path;
  const float2 off = x.xz - centre;
  const float across = dot(off, off) / (sigma * sigma);
  if (across > 18.0) return 0.0;
  const float fade = exp(-path / f.smoke.w);
  const float rise_in = smoothstep(-0.5 * f.flame.x, 0.0, s);
  return f.smoke.x * (r0 / sigma) * (r0 / sigma) * fade * rise_in * exp(-0.5 * across);
}

// ---- the near fires' light in the air, per pixel (R117) ------------------------------------------
//
// volumetrics.md, "Fire". A fire's light is a point light's windowed inverse square, and a froxel
// takes it at its centre: but the froxel is a cell 13% of its distance deep and a few centimetres
// to a metre across, and near the light (the ray's closest approach D within a cell's depth of it)
// the light changes by a factor of many across one cell. The trilinear reconstruction of cell
// centres then draws it as blocks (the owner's rectangles, v25). The scatterer is smooth, the
// light is not, so **the light is taken per pixel and the scatterer from the froxels**: the fill
// writes each cell's scatter per metre (`fire_scatter`, beside the froxels) and the integration
// turns it into scatter x the transmittance to the cell's middle, and the apply integrates the
// fire's light against that along the pixel's own ray, in the angle the ray subtends at the light
// (the substitution t = t_c + D tan(a) of Sun, Ramamoorthi, Narasimhan & Nayar 2005's airlight
// integral, which makes 1 / d^2 flat and leaves only the smooth factors to sample).
// The per-pixel term's weight is 1 within 0.4 of `fire_terms.w` slice depths (at the fire) of the
// light and falls to 0 at it: past it a cell holds the light's gradient to a few per cent.
static const float k_fire_light_inner_share = 0.4;

// How much of fire `f`'s in-scatter along a ray `dir` the apply takes per pixel: the march's share
// of the fire (by the eye's distance, so the hand-over in distance is the flame's) times 1 within the
// ray's closest approach to the light being a few froxel depths there. The fill takes the rest.
float fire_pixel_weight(MediumParams* p, MediumFire f, float3 dir) {
  if (p->fire_scatter == 0 || f.ids.y == 0) return 0.0;
  const float3 at = f.light.xyz;
  const float depth = length(at) * (exp(p->slices.z / float(p->grid.z)) - 1.0);
  const float across = length(cross(dir, at));
  const float outer = p->fire_terms.w * depth;
  return f.emission.w * (1.0 - smoothstep(k_fire_light_inner_share * outer, outer, across));
}

// The fires' light arriving at a point, raw, through the phase towards the eye along `dir`: the
// resolve's windowed inverse square (brdf.slang's `brdf_distance_attenuation`), no closer than the
// flame's radius, unshadowed. The share of a fire the apply takes per pixel is left out (R117).
float3 fire_light(MediumParams* p, float3 x, float3 dir) {
  MediumFire* fires = (MediumFire*)p->fires;
  float3 sum = float3(0.0);
  for (uint i = 0; i < p->fire_count; ++i) {
    const MediumFire f = fires[i];
    const float3 to = f.light.xyz - x;
    const float reach = f.light.w;
    const float d2 = max(dot(to, to), f.base.w * f.base.w);
    if (d2 >= reach * reach) continue;
    const float ratio = d2 / (reach * reach);
    const float window = 1.0 - ratio * ratio;
    const float mu = dot(to, dir) * rsqrt(max(dot(to, to), 1.0e-8));
    sum += (1.0 - fire_pixel_weight(p, f, dir)) *
           (f.light_rgb.rgb * (window * window / d2 * hg_phase(mu, p->dust_albedo.w)));
  }
  return sum;
}

// The scatter grid at a pixel's froxel coordinate `uv` and a distance `t`: the cells' scatter per
// metre times the transmittance to them, trilinear between cell centres (the froxel at slice k
// stands at slice coordinate k + 1/2).
float3 fire_scatter_at(MediumParams* p, float2 uv, float t) {
  const float2 c = clamp(uv - 0.5, float2(0.0), float2(float(p->grid.x) - 1.0, float(p->grid.y) - 1.0));
  const uint2 c0 = uint2(c);
  const uint2 c1 = min(c0 + 1, uint2(p->grid.x - 1, p->grid.y - 1));
  const float2 f = c - float2(c0);
  const float z = clamp(log(max(t, p->slices.x) / p->slices.x) * p->slices.w - 0.5, 0.0, float(p->grid.z - 1));
  const uint k0 = uint(floor(z));
  const uint k1 = min(k0 + 1, p->grid.z - 1);
  const float fz = z - float(k0);
  uint2* cells = (uint2*)p->fire_scatter;
  float3 sum = float3(0.0);
  for (uint corner = 0; corner < 4; ++corner) {
    const uint2 cc = uint2((corner & 1) != 0 ? c1.x : c0.x, (corner & 2) != 0 ? c1.y : c0.y);
    const float w = ((corner & 1) != 0 ? f.x : 1.0 - f.x) * ((corner & 2) != 0 ? f.y : 1.0 - f.y);
    const float3 v0 = unpack_halves(cells[(k0 * p->grid.y + cc.y) * p->grid.x + cc.x]).rgb;
    const float3 v1 = unpack_halves(cells[(k1 * p->grid.y + cc.y) * p->grid.x + cc.x]).rgb;
    sum += w * lerp(v0, v1, fz);
  }
  return sum;
}

// **The near fires' light scattered along the pixel's own ray**, exposed, to `limit`: for each fire
// with a weight, the ray from its closest approach to the light out to the light's reach on both
// sides (cut at the eye and at `limit`), `k_fire_light_samples` midpoints equal in the angle a ray
// point subtends at the light as seen from the closest approach (so the sampling is dense where the
// light is strong and sparse where it is faint, whatever the ray's distance from it), each taking
// the scatter x transmittance the froxels hold there, the light and its phase exactly. A function of
// the pixel's ray alone: no jitter, no frame.
float3 near_fire_light(MediumParams* p, float3 dir, float limit, float2 uv) {
  MediumFire* fires = (MediumFire*)p->fires;
  float3 sum = float3(0.0);
  for (uint i = 0; i < p->fire_count; ++i) {
    const MediumFire f = fires[i];
    const float weight = fire_pixel_weight(p, f, dir);
    if (weight <= 0.0) continue;
    const float3 at = f.light.xyz;
    const float reach = f.light.w;
    const float tc = dot(at, dir);
    const float d2 = max(dot(at, at) - tc * tc, 0.0);
    if (d2 >= reach * reach) continue;
    const float chord = sqrt(reach * reach - d2);
    const float ta = max(tc - chord, 0.0);
    const float tb = min(tc + chord, limit);
    if (!(tb > ta)) continue;
    // The closest approach stands no nearer than the flame's radius: the light is flat inside it.
    const float h = max(sqrt(d2), f.base.w);
    const float a0 = atan((ta - tc) / h);
    const float a1 = atan((tb - tc) / h);
    const uint samples = uint(p->fire_terms.z);
    const float da = (a1 - a0) / float(samples);
    float3 acc = float3(0.0);
    for (uint k = 0; k < samples; ++k) {
      const float u = tan(a0 + (float(k) + 0.5) * da);
      const float t = tc + h * u;
      const float dt = h * (1.0 + u * u) * da;
      const float3 to = at - dir * t;
      const float dd = max(dot(to, to), f.base.w * f.base.w);
      const float ratio = dd / (reach * reach);
      const float window = 1.0 - ratio * ratio;
      const float mu = dot(to, dir) * rsqrt(max(dot(to, to), 1.0e-8));
      acc += fire_scatter_at(p, uv, t) * (window * window / dd * hg_phase(mu, p->dust_albedo.w) * dt);
    }
    sum += weight * f.light_rgb.rgb * acc;
  }
  return sum * frame_exposure(p);
}

// Abramowitz & Stegun 7.1.26 (|error| < 1.5e-7); volumetrics.cpp's `erf_approx`.
float erf_approx(float x) {
  const float a = abs(x);
  const float t = 1.0 / (1.0 + 0.3275911 * a);
  const float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t +
                         0.254829592) * t * exp(-a * a);
  return x < 0.0 ? -y : y;
}

// **The smoke a froxel holds** (R112; volumetrics.cpp's `smoke_cell`, the same arithmetic): the mean
// extinction along the eye's ray between the cell's boundaries t0 and t1, in closed form for the
// column as it stands at the cell's centre `at` — the offset from the column's centre line is a t +
// b along the ray, so its Gaussian integrates to two erfs — with the column's radius widened by
// half the cell's width across. The point sample a cell took before missed a column narrower than a
// slice 13% of the distance deep, or caught it whole, which is the blocks the owner saw stack up
// over a calm fire.
float smoke_cell(MediumFire f, float3 dir, float t0, float t1, float3 at, float width) {
  if (f.smoke.x <= 0.0 || !(t1 > t0)) return 0.0;
  const float3 top = f.base.xyz + float3(0.0, f.flame.x, 0.0);
  const float s = at.y - top.y;
  if (s < -0.5 * f.flame.x) return 0.0;
  const float rise = max(f.smoke.y, 0.05);
  const float rs = max(s, 0.0);
  const float2 slope = f.wind.xz / rise;
  const float path = rs * sqrt(1.0 + dot(slope, slope));
  const float r0 = f.wind.y;
  const float sigma = r0 + f.smoke.z * path;
  const float sigma2 = sigma * sigma + 0.25 * width * width;
  float2 a = dir.xz;
  float2 b = -top.xz;
  if (s > 0.0) {
    a -= slope * dir.y;
    b += slope * top.y;
  }
  const float aa = dot(a, a);
  const float ab = dot(a, b);
  const float bb = dot(b, b);
  float mean = 0.0;
  if (aa < 1.0e-8) {
    if (bb / sigma2 > 18.0) return 0.0;
    mean = exp(-0.5 * bb / sigma2);
  } else {
    const float tc = -ab / aa;
    const float d2 = max(bb - ab * ab / aa, 0.0);
    if (d2 / sigma2 > 18.0) return 0.0;
    const float k = sqrt(aa / (2.0 * sigma2));
    const float span = erf_approx((t1 - tc) * k) - erf_approx((t0 - tc) * k);
    mean = exp(-0.5 * d2 / sigma2) * 0.886226925 * span / (k * (t1 - t0));
  }
  const float fade = exp(-path / f.smoke.w);
  const float rise_in = smoothstep(-0.5 * f.flame.x, 0.0, s);
  return f.smoke.x * (r0 * r0 / sigma2) * fade * rise_in * mean;
}

// **The far flame in a froxel** (R112): a Gaussian blob of the flame's light (volumetrics.h,
// `k_flame_blob_*`) — its emission at density 1 times `k_flame_blob_fill` of the cylinder r^2 pi h —
// its axes widened by half the cell's width, its mean along the ray between the cell's boundaries
// in closed form, so a flame narrower than a slice is held by every slice it crosses in its share
// and never caught whole or missed, and it does not swim between columns as the view turns.
static const float k_flame_blob_across = 0.35;
static const float k_flame_blob_up = 0.17;
static const float k_flame_blob_centre = 0.26;
static const float k_flame_blob_fill = 0.08;
float3 flame_blob_cell(MediumFire f, float3 dir, float t0, float t1, float width) {
  const float r = f.base.w;
  const float h = f.flame.x;
  const float3 c = f.base.xyz + float3(0.0, k_flame_blob_centre * h, 0.0);
  const float w2 = 0.25 * width * width;
  const float sa2 = k_flame_blob_across * k_flame_blob_across * r * r + w2;
  const float su2 = k_flame_blob_up * k_flame_blob_up * h * h + w2;
  const float3 inv = float3(1.0 / sa2, 1.0 / su2, 1.0 / sa2);
  // exp(-q(t) / 2), q = alpha t^2 - 2 beta t + gamma along the ray.
  const float alpha = dot(dir * dir, inv);
  const float beta = dot(dir * c, inv);
  const float gamma = dot(c * c, inv);
  const float tc = beta / alpha;
  const float d2 = max(gamma - beta * beta / alpha, 0.0);
  if (d2 > 36.0) return float3(0.0);
  const float k = sqrt(0.5 * alpha);
  const float span = erf_approx((t1 - tc) * k) - erf_approx((t0 - tc) * k);
  const float mean = exp(-0.5 * d2) * 0.886226925 * span / (k * (t1 - t0));
  // The blob's peak: what the flame emits over its volume, over the Gaussian's (2 pi)^3/2 s s s.
  const float total = k_flame_blob_fill * k_pi * r * r * h;
  const float peak = total / (15.7496099 * sa2 * sqrt(su2));
  return f.emission.rgb * (peak * mean);
}

// What the fires put in a froxel between its boundaries t0 and t1 along `dir`, its centre `x` and
// its width across `width`: the smoke's extinction and scattering (its albedo darker than the
// sand's) as the cell's mean, and the share of a flame the apply does not march as the far blob's
// light. The flame's absorption is the march's alone: a blob a few pixels across absorbs nothing
// worth a froxel.
void fire_sources(MediumParams* p, float3 x, float3 dir, float t0, float t1, float width,
                  inout float sigma, inout float3 scatter, inout float3 emission) {
  MediumFire* fires = (MediumFire*)p->fires;
  for (uint i = 0; i < p->fire_count; ++i) {
    const MediumFire f = fires[i];
    const float smoke = smoke_cell(f, dir, t0, t1, x, width);
    if (smoke > 0.0) {
      sigma += smoke;
      scatter += smoke * float3(p->fire_terms.x);
    }
    const float far = 1.0 - f.emission.w;
    if (far > 0.0) emission += far * flame_blob_cell(f, dir, t0, t1, width);
  }
}

// Where the eye's ray along `dir` is inside a flame's bounds (a vertical cylinder from just below
// its base to its top, `light_rgb.w` of its height, where the field is nothing), before `limit`.
bool flame_chord(MediumFire f, float3 dir, float limit, out float t0, out float t1) {
  t0 = 0.0;
  t1 = 0.0;
  const float rc = k_flame_reach * f.base.w;
  const float2 o = -f.base.xz;
  const float2 d = dir.xz;
  const float a = dot(d, d);
  const float b = dot(o, d);
  const float c = dot(o, o) - rc * rc;
  float lo = 0.0;
  float hi = limit;
  if (a < 1.0e-10) {
    if (c > 0.0) return false;
  } else {
    const float disc = b * b - a * c;
    if (disc <= 0.0) return false;
    const float s = sqrt(disc);
    lo = (-b - s) / a;
    hi = (-b + s) / a;
  }
  const float y0 = f.base.y - 0.05 * f.flame.x;
  const float y1 = f.base.y + f.light_rgb.w * f.flame.x;
  if (abs(dir.y) > 1.0e-7) {
    const float ta = y0 / dir.y;
    const float tb = y1 / dir.y;
    lo = max(lo, min(ta, tb));
    hi = min(hi, max(ta, tb));
  } else if (y0 > 0.0 || y1 < 0.0) {
    return false;
  }
  t0 = max(lo, 0.0);
  t1 = min(hi, limit);
  return t1 > t0;
}

// **The marched flames**: every fire the CPU marked (`emission.w`, its share, over 0), marched along
// the pixel's own ray through its bounds up to the surface, `fire_terms.y` steps offset by the
// pixel's gradient noise (a fixed pattern, no frame in it), its density times its share — the
// froxels draw the rest as the far blob, so the two cross over a band rather than at a step. The
// flames' light, exposed, and their transmittance.
float4 near_flames(MediumParams* p, float3 dir, float limit, uint2 pixel) {
  MediumFire* fires = (MediumFire*)p->fires;
  float3 light = float3(0.0);
  float transmittance = 1.0;
  const uint steps = uint(p->fire_terms.y);
  const float jitter = gradient_noise(float2(pixel));
  for (uint i = 0; i < p->fire_count; ++i) {
    const MediumFire f = fires[i];
    if (f.ids.y == 0) continue;
    float t0, t1;
    if (!flame_chord(f, dir, limit, t0, t1)) continue;
    const float share = f.emission.w;
    const float step = (t1 - t0) / float(steps);
    for (uint k = 0; k < steps; ++k) {
      const float3 x = dir * (t0 + (float(k) + jitter) * step);
      const float density = flame_density(f, x);
      if (density <= 0.0) continue;
      const float s = share * density * f.flame.y;
      const float slice_t = exp(-s * step);
      const float3 e = share * flame_emission(f, x, density);
      light += transmittance * (s > 1.0e-6 ? e * (1.0 - slice_t) / s : e * step);
      transmittance *= slice_t;
    }
  }
  return float4(light * frame_exposure(p), transmittance);
}

// ---- (a) the froxels ---------------------------------------------------------------------------

float3 froxel_centre(MediumParams* p, uint3 cell, out float3 dir) {
  const float2 ndc = float2((float(cell.x) + 0.5) / float(p->grid.x) * 2.0 - 1.0,
                            1.0 - (float(cell.y) + 0.5) / float(p->grid.y) * 2.0);
  dir = view_ray_direction(p->clip_to_ray, ndc);
  return dir * slice_distance(p, float(cell.z) + 0.5);
}

// Each cell: its extinction and the light it scatters towards the eye per metre (albedo-weighted,
// exposed), four halves, from every source at the cell's centre.
[shader("compute")]
[numthreads(4, 4, 4)]
void froxel_fill_main(uint3 id : SV_DispatchThreadID) {
  MediumParams* p = (MediumParams*)g_push.params;
  if (id.x >= p->grid.x || id.y >= p->grid.y || id.z >= p->grid.z) return;
  float3 dir;
  const float3 x = froxel_centre(p, id, dir);
  float sigma = 0.0;
  float3 scatter = float3(0.0);
  if ((p->grid.w & k_source_dust) != 0) {
#ifdef MEDIUM_FOG
    const float s = dust_in_cell(p, x, dir, slice_distance(p, float(id.z)),
                                 slice_distance(p, float(id.z) + 1.0));
#else
    const float s = dust_extinction(p, x);
#endif
    if (s > 0.0) {
      sigma += s;
      scatter += s * p->dust_albedo.rgb;
    }
  }
  {
    const float s = plumes_at(p, x);
    if (s > 0.0) {
      sigma += s;
      scatter += s * p->dust_albedo.rgb;
    }
  }
  // The fires (R85): their smoke, and the flames the apply does not march.
  const bool fires = (p->grid.w & k_source_fire) != 0 && p->fire_count > 0;
  float3 emission = float3(0.0);
  if (fires) {
    // The cell's boundaries along its ray and its width across at its centre (the angle to the next
    // column's centre), for the smoke's and the far flame's means over it.
    const float t0 = slice_distance(p, float(id.z));
    const float t1 = slice_distance(p, float(id.z) + 1.0);
    float3 next;
    froxel_centre(p, uint3(id.x + 1, id.y, id.z), next);
    const float width = length(x) * length(cross(dir, next));
    fire_sources(p, x, dir, t0, t1, width, sigma, scatter, emission);
  }
  float3 light = float3(0.0);
  if (sigma > 0.0) {
#ifdef MEDIUM_SUN_VOLUME
    const float shadow = sun_volume_lit((SunVolumeParams*)g_push.volume, x) * cloud_sun(p, x);
#else
    const float shadow = medium_cascade(p, x) * cloud_sun(p, x);
#endif
    // Exposed, as the clouds' texels are: per metre, the integration and the apply add it as it is.
    light = scatter * source_light(p, x, dir, p->dust_albedo.w, shadow) * frame_exposure(p);
    // The fires' light scattered towards the eye, exposed the same way.
    if (fires) light += scatter * fire_light(p, x, dir) * frame_exposure(p);
  }
#ifdef MEDIUM_FOG
  // The water fog (R466) beside the rest, with its own phase: the layer's mean over the cell, so a
  // slice deeper than the layer holds its share of it.
  if ((p->grid.w & k_source_fog) != 0) {
    MediumFog* f = (MediumFog*)p->fog;
    const float c0 = slice_distance(p, float(id.z));
    const float c1 = slice_distance(p, float(id.z) + 1.0);
    const float top = fog_reference(f, x.xz, f->fog.w) + f->fog.z;
    const float s = layer_optical_depth(f->fog.x, f->fog.y, top, dir.y, c0, c1) / (c1 - c0) *
                    fog_factor(f, x, c1 - c0);
    if (s > 0.0) {
#ifdef MEDIUM_SUN_VOLUME
      const float shadow = sun_volume_lit((SunVolumeParams*)g_push.volume, x) * cloud_sun(p, x);
#else
      const float shadow = medium_cascade(p, x) * cloud_sun(p, x);
#endif
      light += s * fog_light(p, f, x, dir, top, shadow) * frame_exposure(p);
      if (fires) light += s * f->light.x * fire_light(p, x, dir) * frame_exposure(p);
      sigma += s;
      scatter += s * float3(f->light.x);
    }
  }
#endif
  // The far flames' own light, which needs no scatterer: the blob absorbs nothing (fire_sources).
  if (fires) light += emission * frame_exposure(p);
  const uint index = (id.z * p->grid.y + id.y) * p->grid.x + id.x;
  ((uint2*)p->froxels)[index] = pack_halves(float4(light, sigma));
  // The scatter per metre beside it, for the apply's per-pixel fire light (R117): the integration
  // makes it scatter x transmittance.
  if (fires && p->fire_scatter != 0 && p->fire_near != 0)
    ((uint2*)p->fire_scatter)[index] = pack_halves(float4(scatter, 0.0));
}

// ---- (b) the integration -----------------------------------------------------------------------

// Front to back along each column: a slice of extinction s and source S over a length l adds
// S (1 - exp(-s l)) / s through what is already in front of it — the energy-conserving form, exact
// for a constant cell — and the cell then holds the light and the transmittance from the eye to its
// far boundary.
[shader("compute")]
[numthreads(8, 8, 1)]
void froxel_integrate_main(uint3 id : SV_DispatchThreadID) {
  MediumParams* p = (MediumParams*)g_push.params;
  if (id.x >= p->grid.x || id.y >= p->grid.y) return;
  float3 light = float3(0.0);
  float transmittance = 1.0;
  uint2* cells = (uint2*)p->froxels;
  const bool near_fires = p->fire_scatter != 0 && p->fire_near != 0;
  uint2* scatter = (uint2*)p->fire_scatter;
  for (uint k = 0; k < p->grid.z; ++k) {
    const uint index = (k * p->grid.y + id.y) * p->grid.x + id.x;
    const float4 cell = unpack_halves(cells[index]);
    const float length = slice_distance(p, float(k + 1)) - slice_distance(p, float(k));
    const float s = cell.w;
    const float slice_t = exp(-s * length);
    const float3 added = s > 1.0e-7 ? cell.rgb * (1.0 - slice_t) / s : cell.rgb * length;
    // The scatter x the transmittance to the cell's middle, for the per-pixel fire light (R117).
    if (near_fires)
      scatter[index] = pack_halves(float4(unpack_halves(scatter[index]).rgb * (transmittance * exp(-0.5 * s * length)), 0.0));
    light += transmittance * added;
    transmittance *= slice_t;
    cells[index] = pack_halves(float4(light, transmittance));
  }
}

// ---- (c) the apply -----------------------------------------------------------------------------

// The integrated column at a pixel's froxel coordinate `uv` and slice coordinate `s` (0 at the near
// boundary, z at the far one): bilinear across the four columns, linear between boundaries.
float4 integrated_at(MediumParams* p, float2 uv, float s) {
  const float2 c = clamp(uv - 0.5, float2(0.0), float2(float(p->grid.x) - 1.0, float(p->grid.y) - 1.0));
  const uint2 c0 = uint2(c);
  const uint2 c1 = min(c0 + 1, uint2(p->grid.x - 1, p->grid.y - 1));
  const float2 f = c - float2(c0);
  const float sz = clamp(s, 0.0, float(p->grid.z));
  // Boundary b's value is cell b - 1's; boundary 0 is the eye: no light, full transmittance.
  const uint b0 = uint(floor(sz));
  const float fz = sz - float(b0);
  const uint b1 = min(b0 + 1, p->grid.z);
  uint2* cells = (uint2*)p->froxels;
  float4 sum = float4(0.0);
  for (uint corner = 0; corner < 4; ++corner) {
    const uint2 cc = uint2((corner & 1) != 0 ? c1.x : c0.x, (corner & 2) != 0 ? c1.y : c0.y);
    const float w = ((corner & 1) != 0 ? f.x : 1.0 - f.x) * ((corner & 2) != 0 ? f.y : 1.0 - f.y);
    float4 v0 = float4(0.0, 0.0, 0.0, 1.0);
    float4 v1 = float4(0.0, 0.0, 0.0, 1.0);
    if (b0 > 0) v0 = unpack_halves(cells[((b0 - 1) * p->grid.y + cc.y) * p->grid.x + cc.x]);
    if (b1 > 0) v1 = unpack_halves(cells[((b1 - 1) * p->grid.y + cc.y) * p->grid.x + cc.x]);
    sum += w * lerp(v0, v1, fz);
  }
  return sum;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void medium_apply_main(uint3 id : SV_DispatchThreadID) {
  MediumParams* p = (MediumParams*)g_push.params;
  if (id.x >= p->rect.z || id.y >= p->rect.w) return;
  const uint2 target = uint2(p->rect.x + id.x, p->rect.y + id.y);
  float4 color = g_storage_images[p->source.z][target];
  // Depth: the high 32 bits of the pixel's visibility word, reversed-Z; 0 where nothing was drawn.
  const uint64_t word = ((uint64_t*)p->visibility)[id.y * p->source.x + id.x];
  const float depth = asfloat(uint(word >> 32));
  const float2 ndc = float2((float(id.x) + 0.5) / float(p->rect.z) * 2.0 - 1.0,
                            1.0 - (float(id.y) + 0.5) / float(p->rect.w) * 2.0);
  const float3 dir = view_ray_direction(p->clip_to_ray, ndc);
  float distance = 3.0e38;
  if (depth > 0.0) {
    const float4 h = mul(p->clip_to_eye, float4(ndc, depth, 1.0));
    distance = length(h.xyz / h.w);
  }
  const float exposure = frame_exposure(p);
  float3 radiance = color.rgb;
  // The far clouds into the sky's pixels first: they stand behind every froxel.
  bool touched = false;
  if (depth <= 0.0 && (p->grid.w & k_source_clouds) != 0 && p->clouds != 0) {
    const float4 cloud = clouds_at(p, id.xy);
    radiance = radiance * cloud.a + cloud.rgb;  // the texel is exposed already
    touched = true;
  }
  // The marched flames (R85, R112) over what the pixel holds, under the froxels in front of them:
  // the medium between a flame and the surface behind it is the flame's own few metres.
  if ((p->grid.w & k_source_fire) != 0 && p->fire_near != 0) {
    const float4 flame = near_flames(p, dir, distance, id.xy);
    if (flame.a < 1.0 || any(flame.rgb > float3(0.0))) {
      radiance = radiance * flame.a + flame.rgb;
      touched = true;
    }
  }
  // The froxels to the pixel, or to their far boundary and then the dust in closed form beyond it.
  const float2 uv = float2((float(id.x) + 0.5) / float(p->rect.z) * float(p->grid.x),
                           (float(id.y) + 0.5) / float(p->rect.w) * float(p->grid.y));
  const float far = p->slices.y;
  const float s = distance <= p->slices.x ? 0.0 : log(min(distance, far) / p->slices.x) * p->slices.w;
  const float4 inside = integrated_at(p, uv, s);
  float3 light = inside.rgb;
  float transmittance = inside.a;
  // The near fires' light in the air along this pixel's own ray (R117), where the fill left it out.
  if ((p->grid.w & k_source_fire) != 0 && p->fire_near != 0 && p->fire_scatter != 0)
    light += near_fire_light(p, dir, min(distance, far), uv);
#ifdef MEDIUM_FOG
  if (distance > far && (p->grid.w & (k_source_dust | k_source_fog)) != 0) {
    const float4 tail = fog_tail(p, dir, far, distance);
    light += transmittance * tail.rgb * exposure;
    transmittance *= tail.a;
  }
#else
  if (distance > far && (p->grid.w & k_source_dust) != 0) {
    const float tau = dust_optical_depth(p, dir.y, far, distance);
    const float tail_t = exp(-min(tau, 80.0));
    // Unshadowed past the froxels; the sun and the sky at the far boundary's point stand for the
    // rest of the ray.
    const float3 at = dir * far;
    const float3 tail = p->dust_albedo.rgb * source_light(p, at, dir, p->dust_albedo.w, 1.0) * exposure;
    light += transmittance * tail * (1.0 - tail_t);
    transmittance *= tail_t;
  }
#endif
  if (!touched && transmittance >= 1.0 && all(light <= float3(0.0))) return;
  radiance = radiance * transmittance + light;  // the froxels' light and the tail are exposed
  g_storage_images[p->source.z][target] = float4(radiance, 1.0);
}

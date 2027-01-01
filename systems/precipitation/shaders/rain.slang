// The rain (docs/subsystems/precipitation.md, "The rain"; the numbers in
// systems/precipitation/rain_model.h, the measurements in docs/experiments/rain-grounding.md): one
// compute pass over the resolved, linear picture. Each pixel's ray walks a lattice of leaning
// columns round the eye, four levels of them, and each column it crosses offers it one drop.
//
// **No drop is stored and there is no history.** What a cell holds is a hash of its place, where it
// has fallen to is a phase the CPU reduced in f64, and everything is in the eye's frame (ADR-0053):
// the same block is the same bytes.
//
// **The work a pixel does is fixed**: k_first_steps columns in the first shell, k_rest_steps in
// each after it, whatever the rate.

#include "../../../domain/gfx/shaders/material.slang"
#include "../../../domain/gfx/shaders/overhead.slang"
#include "../../../domain/gfx/shaders/sky.slang"
#include "../../../domain/gfx/shaders/view_ray.slang"

// material.slang declares the sampled images and the samplers.
[[vk::binding(1, 0)]] RWTexture2D<float4> g_storage_images[];

static const uint k_levels = 4u;        // precipitation::k_rain_levels
static const uint k_classes = 8u;       // precipitation::k_rain_classes
static const uint k_first_steps = 32u;  // precipitation::k_rain_steps_first
static const uint k_rest_steps = 17u;   // precipitation::k_rain_steps_rest
static const float k_period_m = 64.0;   // precipitation::k_rain_period_m
static const float k_near_m = 0.3;      // nearer than this a drop is on the lens, not in the air
static const float k_cover_margin_m = 0.25;  // a sloped roof's own cell does not shelter its top
static const float k_veil_far_m = 2000.0;    // the rain's depth against the sky

// Mirrors precipitation::RainParams (912 bytes): one view's block, per frame slot.
struct RainParams {
  column_major float4x4 clip_to_eye;
  column_major float4x4 clip_to_ray;
  uint4 rect;        // the view's rectangle of the colour image
  uint4 source;      // x, y its region of the visibility buffer, z the colour's storage slot
  float4 lattice;    // xy the eye on the sheared plane, zw the slope
  float4 shape;      // x the first shell, y a cell's height, z 0, w the veil past the shells
  float4 sun;        // xyz towards the sun, w its share
  float4 sun_light;  // rgb, w 1 with a sky
  float4 ambient;    // rgb the stand-in's, w the eye's height over the world's zero
  uint seed;
  uint light_count;
  uint light_grid;
  uint pad0;
  float4 levels[4];  // x a column's width, y the share of cells filled, z the veil, w unused
  uint64_t visibility;
  uint64_t sky;
  uint64_t lights;
  uint64_t pad1;
  OverheadParams overhead;
  float4 drops[32];  // x diameter, y the streak's height, z the phase, w the opacity
};

struct RainPush {
  uint64_t params;
};
[[vk::push_constant]] ConstantBuffer<RainPush> g_rain;

// ---- the hash ----------------------------------------------------------------------------------

// MurmurHash3's 32-bit finalizer (Austin Appleby, smhasher, public domain), as `finish32` in
// domain/gfx/shaders/opacity_micromap_bake.slang has it.
// engine-credit: smhasher
uint rain_mix(uint h) {
  h ^= h >> 16;
  h *= 0x85ebca6bu;
  h ^= h >> 13;
  h *= 0xc2b2ae35u;
  h ^= h >> 16;
  return h;
}
uint rain_hash(uint a, uint b) { return rain_mix(a * 0x9e3779b1u + b + 0x7f4a7c15u); }
float rain_unit(uint h) { return float(h >> 8) * (1.0 / 16777216.0); }  // [0, 1)

// ---- the light ---------------------------------------------------------------------------------

// What a drop sends the eye of a light it stands in, per steradian: 94% of it spread over the cone
// of 82.5 degrees about the way the light was going, 6% over everything (rain-grounding.md, "What a
// drop shows"), 1 over the sphere. The value inside the cone has both shares in it. `towards` is
// the way to the light, `dir` the way the eye looks. Mirrored by tests/rain_reference.h.
float rain_phase(float3 towards, float3 dir) {
  return dot(towards, dir) > 0.13052619 ? 0.17683923 : 0.00477465;
}

float rain_exposure(RainParams* p) {
  return p->sun_light.w == 0.0 ? 1.0 : sky_exposure((SkyFrame*)((SkyParams*)p->sky)->frame);
}

// A drop's radiance from the sky and the sun, before the exposure: the same two shares of what lies
// ahead of the eye past it and of everything round it.
float3 rain_sky_light(RainParams* p, float3 dir) {
  float3 light;
  float3 sun = p->sun_light.rgb;
  if (p->sun_light.w == 0.0) {
    light = p->ambient.rgb;
  } else {
    SkyParams* sky = (SkyParams*)p->sky;
    SkyFrame* frame = (SkyFrame*)sky->frame;
    const float3 around = 0.5 * (sky_ambient(frame, float3(0.0, 1.0, 0.0)) +
                                 sky_ambient(frame, float3(0.0, -1.0, 0.0)));
    light = 0.94 * sky_ambient(frame, dir) + 0.06 * around;
    if (p->sun.w > 0.0) sun = sky_light_at(sky, float3(0.0, p->ambient.w, 0.0), p->sun.xyz, sun);
  }
  if (p->sun.w > 0.0) light += sun * (p->sun.w * rain_phase(p->sun.xyz, dir));
  return light;
}

// And from the lamps that reach it, unshadowed, and as if none threw a picture (R459): this pass is
// not given the constant that reads one. The directional lights of the array are the sun and the
// moon, which the sky's share is for.
float3 rain_lamp_light(RainParams* p, float3 at, float3 dir) {
  float3 sum = float3(0.0);
  if (p->lights == 0) return sum;
  ResolveLight* lights = (ResolveLight*)p->lights;
  const uint64_t grid = p->light_grid != 0 ? p->lights + uint64_t(p->light_grid) : 0;
  LightWalk walk = light_walk_begin(grid, p->light_count, at);
  uint index;
  while (light_walk_next(walk, index)) {
    const ResolveLight light = lights[index];
    if (light.direction_type.w >= 1.5) continue;
    float3 towards;
    float3 radiance;
    float distance;
    const LightAsk ask = light_ask(p->lights, index, float3(0.0), float3(0.0));  // a point's
    if (light_sample(light, ask, at, towards, radiance, distance))
      sum += radiance * rain_phase(towards, dir);
  }
  return sum;
}

// ---- the drops ---------------------------------------------------------------------------------

struct RainHit {
  float alpha;  // the share of the pixel the drop replaces
  float t;      // how far along the ray
};

// The one drop a column offers the ray: the column's drops fall down a leaning line, the ray passes
// the line at one point, and the cell there holds a streak or none.
RainHit rain_column(RainParams* p, uint level, int2 cell, float3 dir, float pixel, float from,
                    float to) {
  RainHit hit;
  hit.alpha = 0.0;
  hit.t = 0.0;
  const float width = p->levels[level].x;
  const uint wrap = uint(k_period_m / width) - 1u;
  const uint2 place = uint2(cell) & uint2(wrap, wrap);
  uint h = rain_hash(rain_hash(rain_hash(p->seed, level), place.x), place.y);
  const uint drop_class = h & (k_classes - 1u);
  const float4 drop = p->drops[level * k_classes + drop_class];
  h = rain_mix(h + 1u);
  const float jx = rain_unit(h);
  h = rain_mix(h + 1u);
  const float jz = rain_unit(h);
  h = rain_mix(h + 1u);
  const float shift = rain_unit(h);
  // The line, an eighth of a column clear of its sides so that no other column's ray sees it:
  // xz = base - slope * y, in the eye's frame.
  const float2 base = (float2(cell) + 0.125 + 0.75 * float2(jx, jz)) * width - p->lattice.xy;
  const float3 along = float3(-p->lattice.z, 1.0, -p->lattice.w);
  const float3 b3 = float3(base.x, 0.0, base.y);
  // The ray's and the line's nearest points.
  const float b = dot(dir, along);
  const float c = dot(along, along);
  const float e = dot(dir, b3);
  const float f = dot(along, b3);
  const float apart = c - b * b;
  if (apart < 1.0e-6) return hit;  // looking along the fall
  const float y = (b * e - f) / apart;
  // The cell of the line there, and its drop: the lattice falls by the class's phase.
  const float tall = p->shape.y;
  const float at = (y + drop.z) / tall + shift;
  const float k = floor(at);
  const uint rung = uint(int(k)) & (uint(k_period_m / tall) - 1u);
  const uint r = rain_hash(h, rung);
  if (rain_unit(r) >= p->levels[level].y) return hit;
  const float room = tall - drop.y;
  const float low = (k - shift) * tall - drop.z + room * rain_unit(rain_mix(r + 1u));
  const float on = clamp(y, low, low + drop.y);
  const float3 point = b3 + along * on;
  const float t = dot(dir, point);
  if (!(t >= from && t < to)) return hit;
  // The share of the pixel's width the streak covers: a box of the drop's width under a box of the
  // pixel's, which sums over the pixels it crosses to the drop's own width.
  const float footprint = t * pixel;
  const float off = length(dir * t - point);
  const float cover =
      clamp(0.5 * (drop.x + footprint) - off, 0.0, min(drop.x, footprint)) / footprint;
  hit.alpha = cover * drop.w;
  hit.t = t;
  return hit;
}

// The share of the ray between two distances that rain falls through.
float rain_open(RainParams* p, float3 dir, float from, float to, uint samples) {
  if (p->overhead.cells == 0) return 1.0;
  float open = 0.0;
  for (uint i = 0; i < samples; ++i) {
    const float t = from + (to - from) * (float(i) + 0.5) / float(samples);
    if (!overhead_sheltered(p->overhead, dir * t, p->lattice.zw, k_cover_margin_m)) open += 1.0;
  }
  return open / float(samples);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void rain_main(uint3 id : SV_DispatchThreadID) {
  RainParams* p = (RainParams*)g_rain.params;
  if (id.x >= p->rect.z || id.y >= p->rect.w) return;
  const uint2 target = uint2(p->rect.x + id.x, p->rect.y + id.y);
  const uint64_t word = ((uint64_t*)p->visibility)[id.y * p->source.x + id.x];
  const float depth = asfloat(uint(word >> 32));  // reversed-Z, 0 where nothing was drawn
  const float2 texel = float2(2.0 / float(p->rect.z), 2.0 / float(p->rect.w));
  const float2 ndc =
      float2((float(id.x) + 0.5) * texel.x - 1.0, 1.0 - (float(id.y) + 0.5) * texel.y);
  const float3 dir = view_ray_direction(p->clip_to_ray, ndc);
  const float pixel = length(view_ray_direction(p->clip_to_ray, ndc + float2(0.0, texel.y)) - dir);
  float distance = k_veil_far_m;
  if (depth > 0.0) {
    const float4 h = mul(p->clip_to_eye, float4(ndc, depth, 1.0));
    distance = min(length(h.xyz / h.w), k_veil_far_m);
  }
  const float2 slope = p->lattice.zw;
  // How far the ray goes over the sheared plane for each metre: the columns stand on it.
  const float2 over = dir.xz + slope * dir.y;
  const float3 veil_light = rain_sky_light(p, dir);
  float3 light = float3(0.0);
  float left = 1.0;  // what of the background is left
  float from = 0.0;
  for (uint level = 0; level < k_levels && from < distance; ++level) {
    const float shell = p->shape.x * float(1u << level);
    const float to = min(shell, distance);
    // The drops of the shell too narrow to be drawn, as a veil in front of the ones that are.
    const float veil =
        1.0 - exp(-p->levels[level].z * (to - from) * rain_open(p, dir, from, to, 2u));
    light += veil_light * (left * veil);
    left *= 1.0 - veil;
    // The shell's columns, in the order the ray meets them.
    const float width = p->levels[level].x;
    const float start = max(from, k_near_m);
    const float2 q = p->lattice.xy + over * start;
    int2 cell = int2(floor(q / width));
    const int2 stride = int2(over.x < 0.0 ? -1 : 1, over.y < 0.0 ? -1 : 1);
    const float2 edge =
        (float2(cell) + float2(over.x < 0.0 ? 0.0 : 1.0, over.y < 0.0 ? 0.0 : 1.0)) * width;
    const bool2 moves = bool2(abs(over.x) > 1.0e-6, abs(over.y) > 1.0e-6);
    const float2 step_t = float2(moves.x ? width / abs(over.x) : 1.0e30,
                                 moves.y ? width / abs(over.y) : 1.0e30);
    float2 next_t = float2(moves.x ? (edge.x - p->lattice.x) / over.x : 1.0e30,
                           moves.y ? (edge.y - p->lattice.y) / over.y : 1.0e30);
    const uint steps = level == 0u ? k_first_steps : k_rest_steps;
    float at = start;
    for (uint i = 0; i < steps && at < to; ++i) {
      const RainHit hit = rain_column(p, level, cell, dir, pixel, start, to);
      if (hit.alpha > 0.0) {
        const float3 drop_at = dir * hit.t;
        if (!overhead_sheltered(p->overhead, drop_at, slope, k_cover_margin_m)) {
          light += (veil_light + rain_lamp_light(p, drop_at, dir)) * (left * hit.alpha);
          left *= 1.0 - hit.alpha;
        }
      }
      if (next_t.x < next_t.y) {
        at = next_t.x;
        next_t.x += step_t.x;
        cell.x += stride.x;
      } else {
        at = next_t.y;
        next_t.y += step_t.y;
        cell.y += stride.y;
      }
    }
    from = to;
  }
  // Past the last shell every drop is the veil's.
  if (from < distance) {
    // The map's window ends 48 m from the eye at the least, and past it every place is open.
    const float near_end = min(distance, 64.0);
    float path = distance - max(near_end, from);
    if (near_end > from) path += (near_end - from) * rain_open(p, dir, from, near_end, 4u);
    const float veil = 1.0 - exp(-p->shape.w * path);
    light += veil_light * (left * veil);
    left *= 1.0 - veil;
  }
  if (left >= 1.0) return;  // nothing falls between the eye and what this pixel shows
  // Alpha 1 whatever it was: a pixel the resolve left to the stand-in's background carries 0, and
  // the encode drops one that still does (frame_pass.h).
  const float3 behind = g_storage_images[p->source.z][target].rgb;
  g_storage_images[p->source.z][target] = float4(behind * left + light * rain_exposure(p), 1.0);
}

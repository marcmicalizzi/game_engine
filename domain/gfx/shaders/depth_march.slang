// **A ray marched through the frame's own depth** (roadmap R462; docs/experiments/
// depth-march-grounding.md; docs/subsystems/water.md, "Reflections without rays"). Where the ray
// first passes behind what a pixel of this view holds, as that pixel, the distance along the ray
// and how far the answer is to be believed. No bindings, no parameters block and no notion of what
// is on the pixel: the caller reads the pixel's id and shades it. Mirrored operation for operation
// by domain/gfx/depth_march.h, which the cases hold to small made-up depths with no device; change
// the two in one commit.
//
// **The path is walked on the screen and not in space** (McGuire and Mara 2014): the steps are even
// in pixels between the two ends' pixels, so no pixel is read twice, and depth over w and 1 / w are
// affine along them, so each step's depth is exact and not a chord's. A step is several pixels
// where the path is longer than the steps: a crossing found between two samples is halved down to
// one pixel, and what is thinner than a step may be stepped over, which leaves the caller its
// fallback and never a wrong answer.
//
// **What is refused.** One depth a pixel says where a surface starts and not where it ends, so a
// ray behind a pixel's surface may have met it or may be passing behind it. It has met it where the
// two depths, at the pixel the crossing was halved to, are as near as one pixel's walk along the
// ray: the ray stood at that depth within a pixel of there. Past that the belief falls in a line to
// nothing over one more pixel's walk (a surface seen as grazingly as the ray itself moves its own
// depth as much) and `thickness`, so a post in front of a far wall is passed behind and the walk
// goes on: the wall beside it is met when the ray comes out in front of it again. A pixel that
// holds nothing is never in front of anything.
//
// The depth is the visibility buffer's own word, reversed: larger is nearer, 0 is nothing.

struct DepthMarchHit {
  uint2 pixel;     // the pixel whose surface the ray met
  float t;         // metres along the ray, where it stood at that pixel
  float walk_m;    // the ray's own change of view depth over the pixel before
  float reach_m;   // how far behind the surface the belief reaches nothing, view depth
  float belief;    // 1 whole, 0 none: by the depth behind the surface and by the picture's border
};

// The most halvings a step takes to come down to a pixel: 2^14 pixels is wider than any picture.
static const uint k_depth_march_halvings = 14u;
// The picture's border over which the belief falls to nothing, as a share of its width and height:
// a choice, no source read giving a figure (the grounding page, "What is chosen").
static const float k_depth_march_border = 0.1;

// Written out rather than `lerp`, whose rounding is the target's own, so the mirror's is the same.
float depth_march_mix(float a, float b, float at) { return a + (b - a) * at; }
float2 depth_march_mix(float2 a, float2 b, float at) { return a + (b - a) * at; }

float depth_march_read(uint64_t visibility, uint width, uint2 pixel) {
  uint64_t* words = (uint64_t*)visibility;
  return asfloat(uint(words[pixel.y * width + pixel.x] >> 32));
}

uint2 depth_march_pixel(float2 at, uint width, uint height) {
  return uint2(min(uint(max(at.x, 0.0)), width - 1u), min(uint(max(at.y, 0.0)), height - 1u));
}

// The belief left at `pixel` by its distance from the picture's nearest border.
float depth_march_border(uint2 pixel, uint width, uint height) {
  const float2 at = (float2(pixel) + 0.5) / float2(float(width), float(height));
  const float2 side = min(at, 1.0 - at);
  return clamp(min(side.x, side.y) / k_depth_march_border, 0.0, 1.0);
}

// `origin`, on a level surface, and `direction` (unit, climbing) in the frame's space, `view_proj`
// and `eye` the view's; `reach` metres at the most; `steps` samples at the most. False where
// nothing is met.
bool depth_march(uint64_t visibility, uint width, uint height, column_major float4x4 view_proj,
                 float3 eye, float3 origin, float3 direction, float reach, uint steps,
                 float thickness, out DepthMarchHit hit) {
  hit.pixel = uint2(0u, 0u);
  hit.t = 0.0;
  hit.walk_m = 0.0;
  hit.reach_m = 0.0;
  hit.belief = 0.0;
  if (steps == 0u || width == 0u || height == 0u) return false;
  const float4 h0 = mul(view_proj, float4(origin, 1.0));
  const float4 hd = mul(view_proj, float4(direction, 0.0));
  // The ray's end: where it leaves the picture's four sides or passes the near plane (z over w is
  // 1 there), each a plane through clip space the ray starts on the inside of.
  float t_end = reach;
  const float from[5] = {h0.w - h0.x, h0.w + h0.x, h0.w - h0.y, h0.w + h0.y, h0.w - h0.z};
  const float by[5] = {hd.w - hd.x, hd.w + hd.x, hd.w - hd.y, hd.w + hd.y, hd.w - hd.z};
  for (uint i = 0; i < 5; ++i) {
    if (!(from[i] > 0.0)) return false;
    if (by[i] < 0.0) t_end = min(t_end, from[i] / -by[i]);
  }
  // The surface the ray leaves is level and stands in the depth it reads, at each pixel's centre: a
  // ray less than half a pixel over it may be behind that centre's water. So the walk begins where
  // the ray has climbed half a pixel's height at its own view depth, and a ray that never does has
  // no answer here (depth-march-grounding.md, "Leaving the water").
  const float half_pixel =
      abs(view_proj[0].y) / (dot(view_proj[0].xyz, view_proj[0].xyz) * float(width)) +
      abs(view_proj[1].y) / (dot(view_proj[1].xyz, view_proj[1].xyz) * float(height));
  const float climb = direction.y - half_pixel * hd.w;
  if (!(climb > 0.0)) return false;
  const float t_start = half_pixel * h0.w / climb;
  if (!(t_start < t_end)) return false;
  const float4 h1 = h0 + t_end * hd;
  if (!(h0.w > 0.0) || !(h1.w > 0.0)) return false;
  const float k0 = 1.0 / h0.w;
  const float k1 = 1.0 / h1.w;
  const float2 half_size = 0.5 * float2(float(width), float(height));
  const float2 p0 = float2(1.0 + h0.x * k0, 1.0 - h0.y * k0) * half_size;
  const float2 p1 = float2(1.0 + h1.x * k1, 1.0 - h1.y * k1) * half_size;
  const float z0 = h0.z * k0;
  const float z1 = h1.z * k1;
  const float2 across = abs(p1 - p0);
  const float pixels = max(across.x, across.y);
  if (!(pixels >= 1.0)) return false;
  // `t_start` as a share of the path on the screen.
  const float clear = t_start * k0 / ((t_end - t_start) * k1 + t_start * k0);
  const uint count = min(steps, max(uint((1.0 - clear) * pixels), 1u));
  // View depth from the depth word: z over w is A + B / w along every line of sight, A and B the
  // projection's own two numbers, read off its rows.
  const float3 forward = view_proj[3].xyz;
  const float a = dot(view_proj[2].xyz, forward) / max(dot(forward, forward), 1e-12);
  const float b = dot(view_proj[2], float4(eye, 1.0)) - a * dot(view_proj[3], float4(eye, 1.0));

  bool in_front = true;
  float before = clear;
  for (uint step = 1; step <= count; ++step) {
    const float at = depth_march_mix(clear, 1.0, float(step) / float(count));
    const float scene = depth_march_read(
        visibility, width, depth_march_pixel(depth_march_mix(p0, p1, at), width, height));
    const bool behind = scene > depth_march_mix(z0, z1, at);
    if (behind && in_front) {
      float lo = before;
      float hi = at;
      for (uint halving = 0; halving < k_depth_march_halvings; ++halving) {
        if (!((hi - lo) * pixels > 1.0)) break;
        const float middle = 0.5 * (lo + hi);
        const float there = depth_march_read(
            visibility, width, depth_march_pixel(depth_march_mix(p0, p1, middle), width, height));
        if (there > depth_march_mix(z0, z1, middle)) {
          hi = middle;
        } else {
          lo = middle;
        }
      }
      const uint2 pixel = depth_march_pixel(depth_march_mix(p0, p1, hi), width, height);
      const float w_ray = 1.0 / depth_march_mix(k0, k1, hi);
      const float w_before = 1.0 / depth_march_mix(k0, k1, max(hi - 1.0 / pixels, 0.0));
      const float w_scene = b / max(depth_march_read(visibility, width, pixel) - a, 1e-30);
      const float walk = abs(w_ray - w_before);
      const float reach_m = 2.0 * walk + thickness;
      const float gap = w_ray - w_scene;
      if (gap < reach_m) {
        hit.pixel = pixel;
        hit.t = t_end * hi * k1 / ((1.0 - hi) * k0 + hi * k1);
        hit.walk_m = walk;
        hit.reach_m = reach_m;
        hit.belief = clamp((reach_m - gap) / max(reach_m - walk, 1e-12), 0.0, 1.0) *
                     depth_march_border(pixel, width, height);
        return hit.belief > 0.0;
      }
    }
    in_front = !behind;
    before = at;
  }
  return false;
}

// The belief left by which side of the met surface the ray came to. `normal` is the surface's own
// plane, turned to the eye, which is the only side the frame holds: a ray that arrives at the other
// side would see what the picture does not show. How far through the plane the ray goes over
// `reach_m`, against `pixel_m`, a pixel's width there: whole once that is a pixel, nothing for a
// ray along the plane or out of it, a line between. The water's own flat surface always is.
float depth_march_facing(float3 normal, float3 direction, float reach_m, float pixel_m) {
  return clamp(-dot(normal, direction) * reach_m / max(pixel_m, 1e-12), 0.0, 1.0);
}

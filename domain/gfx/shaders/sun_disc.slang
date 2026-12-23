// **A point on the sun's or the moon's disc for a shadow ray** (roadmap R455;
// docs/experiments/sun-disc-shadows.md): what a ray asked of the disc's middle asks instead, so
// that the mean of the answers is the share of the disc a point sees, and a shadow's edge is as wide
// as its caster is far.
//
// No binding, no push constant and no entry point, as brdf.slang and sky.slang have none: the
// resolve and its sun passes aim by `sun_disc_xi` (a pixel's and a frame's), the reference path
// tracer by its own random stream, both through the same points. The arithmetic is mirrored in
// double precision in domain/gfx/tests/sun_disc_reference.h, and the frame's word is packed by
// gfx::pack_sun_disc (sun_disc.h): change one and the others in the same commit.
//
// **One disc.** The radius is the one the sky is drawn with (`SkyParams::sun.w`, `moon.w`, the
// scene's `disc_scale` in it) and the darkening towards the limb is `k_sky_limb`; neither number is
// written here.

#ifndef ENGINE_SUN_DISC_SLANG
#define ENGINE_SUN_DISC_SLANG

#include "sky.slang"

// The disc's luminance over its mean's is A + B mu, mu the cosine at the sun's surface: each
// channel's linear law over its own mean, 1 - u / 3, weighted by the channel's luminance.
static const float k_sun_disc_a = 0.2126 * (1.0 - k_sky_limb.x) / (1.0 - k_sky_limb.x / 3.0) +
                                  0.7152 * (1.0 - k_sky_limb.y) / (1.0 - k_sky_limb.y / 3.0) +
                                  0.0722 * (1.0 - k_sky_limb.z) / (1.0 - k_sky_limb.z / 3.0);
// The share of the disc's light from where the cosine is below mu is A mu^2 + (2 B / 3) mu^3, which
// is 1 at mu = 1, so the second coefficient is what the first leaves.
static const float k_sun_disc_c = 1.0 - k_sun_disc_a;

// A pixel's own turn of the sequence, in whole parts of 2^32: interleaved gradient noise in
// integers (its constants times 2^32), so the same pixel has the same bits on every machine.
uint sun_disc_turn(uint x, uint y) {
  const uint inner = x * 288237660u + y * 25070368u;
  return inner * 52u + uint((uint64_t(inner) * uint64_t(4221604530u)) >> 32);
}

// One coordinate in [0, 1): the frame's 12 bits plus the pixel's turn.
float sun_disc_coordinate(uint at, uint turn) {
  const uint t = (at << 20) + ((turn >> 8) << 8);
  return float(t >> 8) * (1.0 / 16777216.0);
}

// The two coordinates of `pixel` in the frame whose word is `word` (gfx::pack_sun_disc).
float2 sun_disc_xi(uint word, uint2 pixel) {
  return float2(sun_disc_coordinate(word & 4095u, sun_disc_turn(pixel.x, pixel.y)),
                sun_disc_coordinate((word >> 12) & 4095u, sun_disc_turn(pixel.y, pixel.x)));
}

// The share of the disc's radius that word opens: 1 the whole disc, 0 its middle alone.
float sun_disc_share(uint word) { return float(word >> 24) * (1.0 / 255.0); }

// A point of the sun's disc, in radii from its middle, drawn with a density that is the disc's
// luminance: the plain mean of what the points see is then the visibility weighted by the radiance.
// The cosine is the root of the cubic above, from a start never below it and two steps of Newton's.
float2 sun_disc_point(float2 xi) {
  const float v = max(1.0 - xi.x, 1.0 / 16777216.0);
  float mu = sqrt(v / (k_sun_disc_a + k_sun_disc_c * sqrt(v)));
  for (uint i = 0; i < 2; ++i) {
    mu -= (mu * mu * (k_sun_disc_a + k_sun_disc_c * mu) - v) /
          (mu * (2.0 * k_sun_disc_a + 3.0 * k_sun_disc_c * mu));
  }
  const float s = sqrt(max(1.0 - mu * mu, 0.0));
  const float turn = 2.0 * k_sky_pi * xi.y;
  return float2(s * cos(turn), s * sin(turn));
}

// A point of the moon's **lit part**, evenly over its area, x towards the sun's side: a point of the
// whole disc with each chord pressed to what lies past the terminator, whose ellipse stands at
// `towards_sun` (the cosine between the moon's direction and the sun's) of the limb.
float2 moon_disc_point(float2 xi, float towards_sun) {
  const float r = sqrt(xi.x);
  const float turn = 2.0 * k_sky_pi * xi.y;
  const float x = r * cos(turn);
  const float y = r * sin(turn);
  const float half_chord = sqrt(max(1.0 - y * y, 0.0));
  const float along = half_chord > 0.0 ? clamp(x / half_chord, -1.0, 1.0) : 0.0;
  return float2(half_chord * lerp(towards_sun, 1.0, 0.5 * (along + 1.0)), y);
}

// The direction of `p`, in radii along `right` and `up`, on a disc of `radius` round `centre`: the
// inverse of `sky_disc`, whose distance is a ratio of sines.
float3 disc_direction(float3 centre, float3 right, float3 up, float radius, float2 p) {
  const float2 q = p * sin(radius);
  return centre * sqrt(max(1.0 - dot(q, q), 0.0)) + right * q.x + up * q.y;
}

// Two axes across a unit direction. The sun's disc is round, so which two does not matter.
void disc_axes(float3 centre, out float3 right, out float3 up) {
  const float s = centre.z >= 0.0 ? 1.0 : -1.0;
  const float a = -1.0 / (s + centre.z);
  const float b = centre.x * centre.y * a;
  right = float3(1.0 + s * centre.x * centre.x * a, s * b, -s * centre.x);
  up = float3(b, s + centre.y * centre.y * a, -centre.y);
}

// Towards a point of the sun's disc; `centre` is the direction a ray to its middle takes. `share`
// draws the point in towards the middle: the whole pattern, smaller (`sun_disc_share`).
float3 sun_disc_direction(SkyParams* sky, float3 centre, float2 xi, float share) {
  float3 right, up;
  disc_axes(centre, right, up);
  return disc_direction(centre, right, up, sky->sun.w, share * sun_disc_point(xi));
}

// Towards a point of the moon's lit part; `share` as the sun's, towards the disc's middle.
float3 moon_disc_direction(SkyParams* sky, float3 centre, float2 xi, float share) {
  float3 right, up;
  const float c = clamp(dot(centre, sky->sun.xyz), -1.0, 1.0);
  const float3 across = sky->sun.xyz - centre * c;
  const float reach = length(across);
  if (reach > 1e-4) {
    right = across / reach;
    up = cross(centre, right);
  } else {
    disc_axes(centre, right, up);  // full or new: the terminator is the limb, whichever way round
  }
  return disc_direction(centre, right, up, sky->moon.w, share * moon_disc_point(xi, c));
}

#endif  // ENGINE_SUN_DISC_SLANG
